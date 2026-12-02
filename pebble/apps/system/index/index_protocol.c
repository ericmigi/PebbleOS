/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_private.h"

#include <stdlib.h>
#include <string.h>

#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>
#include <pbl/util/base64.h>
#include <pbl/util/math.h>

#include <applib/app_light.h>
#include <applib/app_message/app_message.h>
#include <applib/mic_capture.h>
#include <pebble/services/index_ring.h>

// The Index watchapp's AppMessage protocol, shared with CoreApp's IndexWatchCompanion.
#define KEY_CMD  10000
#define KEY_TEXT 10001
#define KEY_SEQ  10002
#define KEY_ID   10003
//! Moddable's ready handshake: the phone answers it, then pushes the feed.
#define KEY_READY 15025

enum {
  CMD_QUESTION = 1,
  CMD_ANSWER = 2,
  CMD_ERROR = 3,
  CMD_AUDIO = 6,
  CMD_AUDIO_END = 7,
  CMD_ACK = 8,
  CMD_RESEND = 9,
  CMD_DONE = 10,
  CMD_FEED = 11,
  CMD_FEED_PAGE = 12,
  CMD_CONFIRM = 13,
};

#define INBOX_SIZE   1024
#define OUTBOX_SIZE  (INDEX_CHUNK * 4 / 3 + 64)
#define POLL_MS      70
#define END_RETRY_MS 1500
// Past these the phone is taken as gone: until it has the whole recording, then per step.
#define SPOOL_MS       60000
#define REPLY_MS       35000
#define PAGE_MS        5000
#define READY_RETRY_MS 3000

static uint64_t prv_now(void) {
  return pbl_uptime_ms();
}

// Writing
////////////////////////////////////////////////////////////////////////////////

static DictionaryIterator *prv_begin(IndexApp *app) {
  DictionaryIterator *iter;
  if (!app->ready || app->outbox_busy || app_message_outbox_begin(&iter) != APP_MSG_OK) {
    return nullptr;
  }
  return iter;
}

static void prv_int(DictionaryIterator *iter, uint32_t key, int32_t value) {
  const uint8_t width = (value >= INT8_MIN && value <= INT8_MAX)     ? 1
                        : (value >= INT16_MIN && value <= INT16_MAX) ? 2
                                                                     : 4;
  if (width == 1) {
    const int8_t v = value;
    dict_write_int(iter, key, &v, 1, true);
  } else if (width == 2) {
    const int16_t v = value;
    dict_write_int(iter, key, &v, 2, true);
  } else {
    dict_write_int(iter, key, &value, 4, true);
  }
}

static bool prv_send(IndexApp *app) {
  if (app_message_outbox_send() != APP_MSG_OK) {
    return false;
  }
  app->outbox_busy = true;
  return true;
}

// The request
////////////////////////////////////////////////////////////////////////////////

static void prv_cancel(AppTimer **timer) {
  app_timer_cancel(*timer);
  *timer = nullptr;
}

//! Nothing of the request is left running.
static void prv_end_request(IndexApp *app) {
  if (app->recording) {
    app->recording = false;
    index_audio_stop(app);
  }
  prv_cancel(&app->record_timer);
  prv_cancel(&app->poll_timer);
  prv_cancel(&app->reply_timer);
  prv_cancel(&app->end_timer);
  index_audio_free(app);
  app->request = 0;
  app->ring_recording = false;
}

static void prv_start_request(IndexApp *app) {
  prv_end_request(app);
  app->request = app->next_request;
  app->next_request = app->next_request % 30000 + 1;
}

static void prv_reply_timeout(void *data) {
  IndexApp *app = data;
  app->reply_timer = nullptr;
  const bool spool = app->reply_is_spool;
  prv_end_request(app);
  index_feed_failed(app, spool ? "I can't reach your phone" : "your phone didn't answer");
}

//! One reply timer at a time: a stale one would fail a later request.
static void prv_await_reply(IndexApp *app, uint32_t ms) {
  prv_cancel(&app->reply_timer);
  app->reply_is_spool = ms == SPOOL_MS;
  app->reply_timer = app_timer_register(ms, prv_reply_timeout, app);
}

static void prv_end_retry(void *data) {
  IndexApp *app = data;
  app->end_timer = nullptr;
  index_protocol_pump(app);
}

//! One message at a time, as the link frees: the next chunk, or the end again.
void index_protocol_pump(IndexApp *app) {
  if (!app->spool || !app->request) {
    return;
  }
  if (app->spool_sent < app->spool_len) {
    DictionaryIterator *iter = prv_begin(app);
    if (!iter) {
      return;
    }
    const int32_t count = PBL_MIN(INDEX_CHUNK, app->spool_len - app->spool_sent);
    pbl_base64_encode(app->store->base64, sizeof(app->store->base64), app->spool + app->spool_sent,
                      count);
    prv_int(iter, KEY_CMD, CMD_AUDIO);
    prv_int(iter, KEY_ID, app->request);
    prv_int(iter, KEY_SEQ, app->spool_sent);
    dict_write_cstring(iter, KEY_TEXT, app->store->base64);
    if (prv_send(app)) {
      app->spool_sent += count;
    }
    return;
  }
  if (app->recording || (app->end_sent_ms && prv_now() - app->end_sent_ms < END_RETRY_MS)) {
    return;
  }
  DictionaryIterator *iter = prv_begin(app);
  if (!iter) {
    return;
  }
  prv_int(iter, KEY_CMD, CMD_AUDIO_END);
  prv_int(iter, KEY_ID, app->request);
  prv_int(iter, KEY_SEQ, app->spool_len);
  if (app->gesture) {
    dict_write_cstring(iter, KEY_TEXT, app->gesture);
  }
  if (prv_send(app)) {
    // Again until DONE: the end, or the reply, may be lost.
    app->end_sent_ms = prv_now();
    prv_cancel(&app->end_timer);
    app->end_timer = app_timer_register(END_RETRY_MS, prv_end_retry, app);
  }
}

// Recording
////////////////////////////////////////////////////////////////////////////////

void index_protocol_end_recording(IndexApp *app) {
  if (!app->recording) {
    return;
  }
  app->recording = false;
  prv_cancel(&app->record_timer);
  prv_cancel(&app->poll_timer);
  index_audio_stop(app);
  index_feed_recording_stopped(app);
  app->end_sent_ms = 0;
  prv_await_reply(app, SPOOL_MS);
  index_protocol_pump(app);
}

static void prv_record_timeout(void *data) {
  IndexApp *app = data;
  app->record_timer = nullptr;
  index_protocol_end_recording(app);
}

//! Every POLL_MS while recording: a waveform bar, more to spool, and listening for the end.
static void prv_poll(void *data) {
  IndexApp *app = data;
  app->poll_timer = nullptr;
  if (!app->recording) {
    return;
  }
  const uint32_t rms = index_audio_take_rms(app);
  index_feed_push_level(app, index_level_update(&app->peak_db10, rms));
  // Stopped by the system, a full spool or a pause after speaking: what was recorded still goes.
  // The ring's release ends its own recordings.
  if (!mic_capture_is_active() ||
      (!app->ring_recording && index_endpoint_update(&app->endpoint, rms, POLL_MS))) {
    index_protocol_end_recording(app);
    return;
  }
  index_protocol_pump(app);
  app->poll_timer = app_timer_register(POLL_MS, prv_poll, app);
}

//! Allows the call the last answer asked about; the phone answers with what the agent did.
static void prv_confirm(IndexApp *app) {
  char call[INDEX_CONFIRM_SIZE];
  strncpy(call, app->confirm, sizeof(call));
  const int32_t rid = app->confirm_rid;
  app->confirm[0] = '\0';
  index_feed_listen(app, false);
  prv_start_request(app);
  DictionaryIterator *iter = prv_begin(app);
  if (iter) {
    prv_int(iter, KEY_CMD, CMD_CONFIRM);
    prv_int(iter, KEY_ID, app->request);
    prv_int(iter, KEY_SEQ, rid);
    dict_write_cstring(iter, KEY_TEXT, call);
  }
  if (!iter || !prv_send(app)) {
    prv_end_request(app);
    index_feed_failed(app, "I can't reach your phone");
    return;
  }
  prv_await_reply(app, REPLY_MS);
}

void index_protocol_record(IndexApp *app, const char *gesture) {
  if (app->recording) {
    index_protocol_end_recording(app);
    return;
  }
  if (index_feed_busy(app)) {
    return;
  }
  if (app->confirm[0]) {
    prv_confirm(app);
    return;
  }
  prv_start_request(app);
  app->feed_offset = 0; // the phone's next feed is the latest again
  app->gesture = gesture;
  app->spool_sent = 0;
  app->end_sent_ms = 0;
  app->recording = true;
  const int result = index_audio_start(app);
  if (result != MicCaptureStartOk) {
    PBL_LOG_WRN("Mic capture failed: %d", result);
    prv_end_request(app);
    index_feed_show_notice(app, result == MicCaptureStartErrUnavailable
                                    ? "This watch has no microphone."
                                : result == MicCaptureStartErrPermissionDenied
                                    ? "Allow Index to use the microphone in the Pebble app."
                                    : "I can't listen right now.");
    return;
  }
  index_feed_listen(app, true);
  app->record_timer = app_timer_register(INDEX_MAX_RECORDING_MS, prv_record_timeout, app);
  app->poll_timer = app_timer_register(POLL_MS, prv_poll, app);
}

void index_protocol_cancel_recording(IndexApp *app) {
  if (!app->recording) {
    return;
  }
  prv_end_request(app);
  index_feed_cancel_listening(app, nullptr);
}

// The feed
////////////////////////////////////////////////////////////////////////////////

static void prv_page_timeout(void *data) {
  IndexApp *app = data;
  app->page_timer = nullptr;
  app->page_wanted = -1;
}

void index_protocol_page(IndexApp *app, bool down) {
  const int16_t want = app->feed_offset + (down ? -INDEX_FEED_TURNS : INDEX_FEED_TURNS);
  if (want < 0 || app->page_wanted >= 0 || index_feed_busy(app)) {
    return;
  }
  DictionaryIterator *iter = prv_begin(app);
  if (iter) {
    prv_int(iter, KEY_CMD, CMD_FEED_PAGE);
    prv_int(iter, KEY_SEQ, want);
  }
  if (!iter || !prv_send(app)) {
    index_feed_show_notice(app, "Connect your phone for more.");
    return;
  }
  app->page_wanted = want;
  prv_cancel(&app->page_timer);
  app->page_timer = app_timer_register(PAGE_MS, prv_page_timeout, app);
}

void index_protocol_turn_idle(IndexApp *app) {
  IndexStore *store = app->store;
  if (store->staged_pending) {
    store->staged_pending = false;
    index_feed_set_turns(app, store->staged_latest);
  }
}

//! Parses a card into `item`, as a plain reply of the raw text if it isn't one.
static void prv_card_item(const char *json, size_t len, IndexItem *item, char *confirm,
                          size_t confirm_size, int32_t *rid) {
  IndexCard card = {
    .text = item->text,
    .text_size = sizeof(item->text),
    .confirm = confirm,
    .confirm_size = confirm_size,
  };
  if (index_json_parse_card(json, len, &card)) {
    item->type = card.widget == IndexWidgetNone ? IndexItemReply : IndexItemCard;
    item->widget = card.widget;
    if (rid) {
      *rid = card.rid;
    }
    index_layout_collapse_newlines(item->text);
  } else {
    item->type = IndexItemReply;
    item->widget = IndexWidgetNone;
    index_feed_set_text(item, json);
    if (confirm_size) {
      confirm[0] = '\0';
    }
  }
}

static void prv_feed_turn(IndexApp *app, int32_t index, int32_t count, const char *text,
                          size_t len) {
  IndexStore *store = app->store;
  if (count <= 0) {
    store->staged_count = 0;
    store->staged_mask = 0;
    if (app->page_wanted >= 0) {
      index_feed_show_notice(
          app, app->page_wanted > app->feed_offset ? "Nothing earlier." : "Nothing newer.");
    } else if (index_feed_busy(app)) {
      store->staged_pending = true;
      store->staged_latest = true;
    } else {
      index_feed_set_turns(app, true); // the phone has no feed at all
    }
    app->page_wanted = -1;
    prv_cancel(&app->page_timer);
    return;
  }
  if (index == 0 || count != store->staged_count) {
    store->staged_count = count;
    store->staged_mask = 0;
    store->staged_pending = false;
  }
  // Oldest first: the page keeps the latest INDEX_FEED_TURNS.
  if (index < 0 || index >= count) {
    return;
  }
  const int32_t keep = PBL_MIN(count, INDEX_FEED_TURNS);
  const int32_t slot = index - (count - keep);
  if (slot < 0 || slot >= INDEX_FEED_TURNS) {
    return;
  }
  IndexItem *question = &store->staged[2 * slot];
  IndexItem *answer = &store->staged[2 * slot + 1];
  char confirm[INDEX_CONFIRM_SIZE];
  IndexCard card = {
    .text = answer->text,
    .text_size = sizeof(answer->text),
    .confirm = confirm,
    .confirm_size = sizeof(confirm),
  };
  if (!index_json_parse_turn(text, len, question->text, sizeof(question->text), &card)) {
    PBL_LOG_WRN("Bad feed turn %d", (int)index);
    return;
  }
  question->type = IndexItemQuery;
  question->widget = IndexWidgetNone;
  index_layout_collapse_newlines(question->text);
  answer->type = card.widget == IndexWidgetNone ? IndexItemReply : IndexItemCard;
  answer->widget = card.widget;
  index_layout_collapse_newlines(answer->text);
  store->staged_mask |= 1u << slot;
  if (store->staged_mask != (1u << keep) - 1) {
    return;
  }
  const bool paged = app->page_wanted >= 0;
  if (paged) {
    app->feed_offset = app->page_wanted;
  }
  app->page_wanted = -1;
  prv_cancel(&app->page_timer);
  store->staged_mask = 0;
  if (index_feed_busy(app)) {
    store->staged_pending = true;
    store->staged_latest = !paged;
  } else {
    index_feed_set_turns(app, !paged);
  }
}

// Receiving
////////////////////////////////////////////////////////////////////////////////

static int32_t prv_tuple_int(const Tuple *t) {
  if (!t || (t->type != TUPLE_INT && t->type != TUPLE_UINT)) {
    return 0;
  }
  const bool sign = t->type == TUPLE_INT;
  switch (t->length) {
    case 1:
      return sign ? t->value->int8 : t->value->uint8;
    case 2:
      return sign ? t->value->int16 : t->value->uint16;
    case 4:
      return sign ? t->value->int32 : (int32_t)t->value->uint32;
    default:
      return 0;
  }
}

static void prv_received(DictionaryIterator *iter, void *context) {
  IndexApp *app = context;
  if (!app->ready) {
    PBL_LOG_INFO("Phone ready");
  }
  app->ready = true;
  prv_cancel(&app->ready_timer);
  const Tuple *cmd_tuple = dict_find(iter, KEY_CMD);
  if (!cmd_tuple) {
    index_protocol_pump(app); // the handshake's answer
    return;
  }
  const int32_t cmd = prv_tuple_int(cmd_tuple);
  const int32_t seq = prv_tuple_int(dict_find(iter, KEY_SEQ));
  const Tuple *id_tuple = dict_find(iter, KEY_ID);
  const int32_t id = prv_tuple_int(id_tuple);
  const Tuple *text_tuple = dict_find(iter, KEY_TEXT);
  // TEXT is used in place: only when it is terminated within the tuple.
  const bool has_text =
      text_tuple && text_tuple->type == TUPLE_CSTRING &&
      strnlen(text_tuple->value->cstring, text_tuple->length) < text_tuple->length;
  const char *text = has_text ? text_tuple->value->cstring : "";
  const size_t len = strlen(text);

  if (cmd == CMD_FEED) {
    prv_feed_turn(app, seq, id, text, len);
    index_protocol_pump(app);
    return;
  }
  if (!app->request || !id_tuple || id != app->request) {
    index_protocol_pump(app); // a late reply
    return;
  }
  IndexStore *store = app->store;
  switch (cmd) {
    case CMD_ACK:
      break; // one RAM spool: nothing to let go early
    case CMD_RESEND:
      if (app->spool && seq >= 0 && seq <= app->spool_len) {
        app->spool_sent = PBL_MIN(app->spool_sent, seq);
      }
      break;
    case CMD_DONE:
      if (app->spool && !app->recording && seq == app->spool_len) {
        index_audio_free(app);
        prv_cancel(&app->end_timer);
        prv_await_reply(app, REPLY_MS);
      }
      break;
    case CMD_QUESTION: {
      // Nothing heard: no answer follows. Otherwise the answer gets its own REPLY_MS.
      bool blank = true;
      for (const char *p = text; *p && blank; p++) {
        blank = *p == ' ' || *p == '\n' || *p == '\t' || *p == '\r';
      }
      if (blank) {
        prv_end_request(app);
      } else {
        prv_await_reply(app, REPLY_MS);
      }
      index_feed_heard(app, text);
      break;
    }
    case CMD_ANSWER:
      prv_end_request(app);
      app_light_enable_interaction();
#ifdef CONFIG_SERVICE_INDEX_RING
      pbl_bt_index01_boost(true);
#endif
      prv_card_item(text, len, &store->answer, app->confirm, sizeof(app->confirm),
                    &app->confirm_rid);
      index_feed_answered(app);
      break;
    case CMD_ERROR:
      prv_end_request(app);
      app_light_enable_interaction();
#ifdef CONFIG_SERVICE_INDEX_RING
      pbl_bt_index01_boost(true);
#endif
      index_feed_failed(app, text);
      break;
    default:
      break;
  }
  index_protocol_pump(app);
}

static void prv_dropped(AppMessageResult reason, void *context) {
  PBL_LOG_WRN("Inbox dropped: %d", (int)reason);
}

//! A failed send counts as sent: the phone asks again for what it lacks.
static void prv_sent(DictionaryIterator *iter, void *context) {
  IndexApp *app = context;
  app->outbox_busy = false;
  index_protocol_pump(app);
}

static void prv_failed(DictionaryIterator *iter, AppMessageResult reason, void *context) {
  PBL_LOG_WRN("Outbox failed: %d", (int)reason);
  prv_sent(iter, context);
}

// Nothing else goes until the phone answers this; resent until it does.
static void prv_send_ready(void *context) {
  IndexApp *app = context;
  app->ready_timer = nullptr;
  if (app->ready) {
    return;
  }
  DictionaryIterator *iter;
  if (!app->outbox_busy && app_message_outbox_begin(&iter) == APP_MSG_OK) {
    prv_int(iter, KEY_READY, 1);
    prv_send(app);
  }
  app->ready_timer = app_timer_register(READY_RETRY_MS, prv_send_ready, app);
}

void index_protocol_init(IndexApp *app) {
  app->next_request = 1 + rand() % 30000;
  app->page_wanted = -1;
  app_message_set_context(app);
  app_message_register_inbox_received(prv_received);
  app_message_register_inbox_dropped(prv_dropped);
  app_message_register_outbox_sent(prv_sent);
  app_message_register_outbox_failed(prv_failed);
  app_message_open(INBOX_SIZE, OUTBOX_SIZE);
  prv_send_ready(app);
}

void index_protocol_deinit(IndexApp *app) {
  prv_end_request(app);
  prv_cancel(&app->page_timer);
  prv_cancel(&app->ready_timer);
  app_message_deregister_callbacks();
}

#endif
