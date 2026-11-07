/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_geometry.h"
#include "index_history.h"
#include "index_private.h"

#include <stdio.h>
#include <string.h>

#include <pbl/crc/crc.h>
#include <pbl/kernel/time.h>
#include <pbl/services/clock.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>

#include <applib/graphics/gdraw_command.h>
#include <applib/graphics/gdraw_command_list.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/text.h>
#include <applib/persist.h>
#include <applib/preferred_content_size.h>
#include <applib/ui/animation_timing.h>
#include <resource/resource_ids.auto.h>
#include <syscall/syscall.h>

// Tall enough for the longest reply the phone sends.
#define TEXT_MAX_HEIGHT 4000

#define NMAX         ANIMATION_NORMALIZED_MAX
#define FRAME_MS     33
#define NOTICE_MS    3500
#define BAR_SHOW_MS  500
#define SCROLL_MS    250
#define FADE_MS      200
#define RISE_MS      300
#define RISE         40
#define THINK_MIN_MS 800

// The saved turns, in one of two banks so the last good copy survives a failed write: the
// active bank, then per bank its length, CRC and the bytes 256 at a time.
#define HISTORY_KEY_BANK     0x49445800
#define HISTORY_KEY(bank, n) (HISTORY_KEY_BANK + 0x100 * ((bank) + 1) + (n))
#define HISTORY_LENGTH       0
#define HISTORY_CRC          1
#define HISTORY_CHUNK        2

static uint64_t prv_now(void) {
  return pbl_uptime_ms();
}

static void prv_dirty(IndexApp *app) {
  layer_mark_dirty(&app->layer);
}

//! A shade's grey: 85 light, 170 dark, 255 black.
static GColor prv_ink(uint8_t shade) {
  return shade >= 255 ? GColorBlack : shade >= 170 ? GColorDarkGray : GColorLightGray;
}

//! Normalised progress `elapsed` of the way through `duration`.
static int32_t prv_progress(uint64_t since, uint64_t now, uint32_t duration) {
  const uint64_t elapsed = now - since;
  return elapsed >= duration ? NMAX : (int32_t)(elapsed * NMAX / duration);
}

// Sizing
////////////////////////////////////////////////////////////////////////////////

static int16_t prv_text_width(IndexItemType type) {
  return type == IndexItemCard ? COLUMN - 2 * CARD_MARGIN - 2 * CARD_TEXT_INSET
                               : COLUMN - BUBBLE_INSET - 16;
}

static GSize prv_measure(IndexApp *app, const char *text, int16_t width) {
  return app_graphics_text_layout_get_content_size(text, app->font,
                                                   GRect(0, 0, width, TEXT_MAX_HEIGHT),
                                                   GTextOverflowModeWordWrap, GTextAlignmentLeft);
}

static int16_t prv_bubble_height(IndexApp *app, int lines) {
  return lines * app->metrics.line_height - app->metrics.text_top + 2 + 2 * INDEX_BUBBLE_TEXT_GAP;
}

void index_feed_set_text(IndexItem *item, const char *text) {
  strncpy(item->text, text, INDEX_TEXT_SIZE - 1);
  item->text[INDEX_TEXT_SIZE - 1] = '\0';
  index_layout_collapse_newlines(item->text);
}

void index_feed_size_item(IndexApp *app, IndexItem *item) {
  const int16_t width = prv_text_width(item->type);
  const GSize size = prv_measure(app, item->text, width);
  const int16_t lh = app->metrics.line_height;
  item->lines = MAX(1, (size.h + lh / 2) / lh);
  item->card = 0;
  item->shade = 255;
  item->text_shade = 255;
  item->rise = 0;
  if (item->type == IndexItemQuery) {
    // The bubble hugs its widest line.
    item->w = size.w + 18;
    item->x = LEFT + COLUMN - MARGIN - item->w;
    item->h = prv_bubble_height(app, item->lines);
  } else if (item->type == IndexItemCard) {
    // The beeper icon's ink starts 3 rows down: the text centres against it.
    const int16_t ink_top = item->widget == IndexWidgetBeeper ? 3 : 0;
    item->x = LEFT + CARD_MARGIN;
    item->w = COLUMN - 2 * CARD_MARGIN;
    item->card = 2 * INDEX_CARD_TEXT_GAP + item->lines * lh - app->metrics.text_top - ink_top +
                 ICON_ABOVE + 2;
    item->h = item->card + ICON_BELOW;
  } else {
    item->x = LEFT + MARGIN;
    item->w = COLUMN - BUBBLE_INSET;
    item->h = prv_bubble_height(app, item->lines);
  }
}

void index_feed_relayout(IndexApp *app) {
  IndexStore *store = app->store;
  app->content_height = index_layout_stack(store->items, store->count, &app->metrics);
  app->offset = index_layout_clamp(app->offset, app->content_height, &app->metrics);
  prv_dirty(app);
}

static int16_t prv_max_offset(IndexApp *app) {
  return index_layout_max_offset(app->content_height, &app->metrics);
}

static int16_t prv_rest_offset(IndexApp *app, int index) {
  return index_layout_rest_offset(app->store->items, app->store->count, index, app->content_height,
                                  &app->metrics);
}

// Scrolling
////////////////////////////////////////////////////////////////////////////////

static void prv_hide_bar(void *data) {
  IndexApp *app = data;
  app->bar_timer = nullptr;
  app->bar_visible = false;
  prv_dirty(app);
}

//! The position bar shows while the reader scrolls and hides 500 ms after.
static void prv_show_bar(IndexApp *app) {
  app->bar_visible = true;
  if (app->bar_timer) {
    app_timer_reschedule(app->bar_timer, BAR_SHOW_MS);
  } else {
    app->bar_timer = app_timer_register(BAR_SHOW_MS, prv_hide_bar, app);
  }
}

static void prv_set_offset(IndexApp *app, int16_t offset) {
  if (offset == app->offset) {
    return;
  }
  app->offset = offset;
  if (app->bar_visible) {
    prv_show_bar(app);
  }
  prv_dirty(app);
}

static void prv_scroll_update(Animation *animation, const AnimationProgress progress) {
  IndexApp *app = index_app();
  const int16_t from = app->scroll_from;
  const int16_t to = app->scroll_to;
  if (app->scroll_kind == IndexScrollMoook) {
    app->step_progress = progress;
    prv_set_offset(app, index_moook(progress, from, to));
    prv_dirty(app); // the wind-up's first frame holds the page and stretches the icons
  } else {
    prv_set_offset(app, from + (to - from) * progress / NMAX);
  }
}

static void prv_scroll_stopped(Animation *animation, bool finished, void *context) {
  IndexApp *app = context;
  if (animation == app->scroll) {
    app->scroll = nullptr;
    app->stepping = false;
    prv_dirty(app);
  }
}

static const AnimationImplementation s_scroll_impl = {.update = prv_scroll_update};

//! To `offset` (clamped) over `duration_ms`, or at once for 0.
static void prv_scroll(IndexApp *app, int16_t offset, IndexScrollKind kind, uint32_t duration_ms) {
  Animation *running = app->scroll;
  app->scroll = nullptr;
  animation_unschedule(running);
  if (app->stepping) {
    // A step cut short never reaches its end: stand its icons straight.
    app->stepping = false;
    prv_dirty(app);
  }
  offset = index_layout_clamp(offset, app->content_height, &app->metrics);
  if (!duration_ms || offset == app->offset) {
    prv_set_offset(app, offset);
    return;
  }
  Animation *animation = animation_create();
  if (!animation) {
    prv_set_offset(app, offset);
    return;
  }
  app->scroll_from = app->offset;
  app->scroll_to = offset;
  app->scroll_kind = kind;
  app->step_progress = 0;
  app->stepping = kind == IndexScrollMoook;
  animation_set_implementation(animation, &s_scroll_impl);
  animation_set_handlers(animation, (AnimationHandlers){.stopped = prv_scroll_stopped}, app);
  animation_set_duration(animation, duration_ms);
  if (kind == IndexScrollFling) {
    animation_set_custom_curve(animation, index_ease_out_cubic);
  } else {
    // A ScrollLayer eases out when it interrupts another scroll.
    animation_set_curve(animation, kind == IndexScrollMoook ? AnimationCurveLinear
                                   : running                ? AnimationCurveEaseOut
                                                            : AnimationCurveEaseInOut);
  }
  app->scroll = animation;
  animation_schedule(animation);
}

void index_feed_scroll_to(IndexApp *app, int16_t offset, bool animated) {
  prv_scroll(app, offset, IndexScrollEase, animated ? SCROLL_MS : 0);
}

bool index_feed_step(IndexApp *app, bool down) {
  const int16_t from = app->stepping ? app->scroll_to : app->offset;
  int16_t stop;
  if (!index_layout_next_stop(app->store->items, app->store->count, app->content_height, from, down,
                              &app->metrics, &stop)) {
    return false;
  }
  prv_show_bar(app);
  prv_scroll(app, stop, IndexScrollMoook, INDEX_MOOOK_MS);
  if (app->stepping) {
    app->scroll_from = from; // a step cut short goes on from its target
  }
  return true;
}

void index_feed_scroll_by_drag(IndexApp *app, int16_t offset) {
  if (!app->bar_visible) {
    prv_show_bar(app);
  }
  prv_scroll(app, offset, IndexScrollEase, 0);
}

void index_feed_stop_scroll(IndexApp *app) {
  app->trail_count = 0;
  prv_scroll(app, app->offset, IndexScrollEase, 0);
}

void index_feed_track(IndexApp *app, int16_t y, uint32_t ms) {
  if (app->trail_count == INDEX_FLING_SAMPLES) {
    memmove(app->trail, app->trail + 1, (INDEX_FLING_SAMPLES - 1) * sizeof(app->trail[0]));
    app->trail_count--;
  }
  app->trail[app->trail_count++] = (IndexTouchSample){.y = y, .ms = ms};
}

void index_feed_fling(IndexApp *app, uint32_t release_ms) {
  int16_t distance;
  uint32_t duration;
  if (index_fling(app->trail, app->trail_count, release_ms, app->offset, prv_max_offset(app),
                  &distance, &duration)) {
    prv_scroll(app, app->offset + distance, IndexScrollFling, duration);
  }
  app->trail_count = 0;
}

// Notices and the clock
////////////////////////////////////////////////////////////////////////////////

static void prv_notice_done(void *data) {
  IndexApp *app = data;
  app->notice_timer = nullptr;
  app->notice[0] = '\0';
  prv_dirty(app);
}

void index_feed_show_notice(IndexApp *app, const char *text) {
  strncpy(app->notice, text, sizeof(app->notice) - 1);
  app->notice[sizeof(app->notice) - 1] = '\0';
  app_timer_cancel(app->notice_timer);
  app->notice_timer = app_timer_register(NOTICE_MS, prv_notice_done, app);
  prv_dirty(app);
}

void index_feed_refresh_time(IndexApp *app) {
  const time_t now = sys_get_time();
  struct pbl_tm tm;
  sys_localtime_r(&now, &tm);
  if (clock_is_24h_style()) {
    snprintf(app->clock, sizeof(app->clock), "%02d:%02d", tm.tm_hour, tm.tm_min);
  } else {
    snprintf(app->clock, sizeof(app->clock), "%d:%02d %s", tm.tm_hour % 12 ? tm.tm_hour % 12 : 12,
             tm.tm_min, tm.tm_hour < 12 ? "AM" : "PM");
  }
  prv_dirty(app);
}

// Saved turns
////////////////////////////////////////////////////////////////////////////////

//! The last turns on the page, unless they are what was saved last.
static void prv_save_history(IndexApp *app) {
  const IndexStore *store = app->store;
  int queries[INDEX_HISTORY_TURNS];
  const int turns = index_history_turns(store->items, store->count, queries, INDEX_HISTORY_TURNS);
  uint8_t *buf = index_bulk_alloc(INDEX_HISTORY_MAX);
  if (!buf) {
    return;
  }
  const size_t len = index_history_encode(store->items, queries, turns, buf, INDEX_HISTORY_MAX);
  const uint32_t crc = pbl_crc32(0, buf, len);
  if (len && crc != app->history_crc) {
    // Into the other bank, which becomes the active one only once it is whole.
    const int bank = !persist_read_int(HISTORY_KEY_BANK);
    bool ok = true;
    for (size_t at = 0; at < len && ok; at += PERSIST_DATA_MAX_LENGTH) {
      const int n = MIN(PERSIST_DATA_MAX_LENGTH, len - at);
      ok = persist_write_data(HISTORY_KEY(bank, HISTORY_CHUNK + at / PERSIST_DATA_MAX_LENGTH),
                              buf + at, n) == n;
    }
    ok = ok && persist_write_int(HISTORY_KEY(bank, HISTORY_CRC), crc) >= 0 &&
         persist_write_int(HISTORY_KEY(bank, HISTORY_LENGTH), len) >= 0 &&
         persist_write_int(HISTORY_KEY_BANK, bank) >= 0;
    if (ok) {
      app->history_crc = crc;
    }
  }
  index_bulk_free(buf);
}

static void prv_load_history(IndexApp *app) {
  const int bank = persist_read_int(HISTORY_KEY_BANK) ? 1 : 0;
  const int32_t len = persist_read_int(HISTORY_KEY(bank, HISTORY_LENGTH));
  if (len < 2 || len > INDEX_HISTORY_MAX) {
    return;
  }
  uint8_t *buf = index_bulk_alloc(len);
  if (!buf) {
    return;
  }
  bool whole = true;
  for (int32_t at = 0; at < len && whole; at += PERSIST_DATA_MAX_LENGTH) {
    const int n = MIN(PERSIST_DATA_MAX_LENGTH, len - at);
    whole = persist_read_data(HISTORY_KEY(bank, HISTORY_CHUNK + at / PERSIST_DATA_MAX_LENGTH),
                              buf + at, n) == n;
  }
  const uint32_t crc = pbl_crc32(0, buf, len);
  if (whole && crc == (uint32_t)persist_read_int(HISTORY_KEY(bank, HISTORY_CRC))) {
    IndexStore *store = app->store;
    store->count = index_history_decode(buf, len, store->items, 2 * INDEX_HISTORY_TURNS);
    for (int i = 0; i < store->count; i++) {
      index_feed_size_item(app, &store->items[i]);
    }
    app->history_crc = crc;
  }
  index_bulk_free(buf);
}

// A turn: listen, lift, think, land the result under the question, regrow the mic
////////////////////////////////////////////////////////////////////////////////

bool index_feed_busy(IndexApp *app) {
  return app->phase != IndexPhaseIdle;
}

static void prv_frame(void *data);

static void prv_run_frames(IndexApp *app) {
  if (!app->frame_timer) {
    app->frame_timer = app_timer_register(FRAME_MS, prv_frame, app);
  }
}

static void prv_set_idle(IndexApp *app) {
  app->phase = IndexPhaseIdle;
  app->cancellable = false;
  app->unfold_image = nullptr;
  app->landing_item = -1;
  if (app->cube_frame) {
    gbitmap_destroy(app->cube_frame);
    app->cube_frame = nullptr;
  }
  prv_dirty(app);
  index_protocol_turn_idle(app);
}

static void prv_unfold_start(IndexApp *app, GDrawCommandImage *image, int16_t cx, int16_t cy,
                             bool unfold_only) {
  const GSize size = gdraw_command_image_get_bounds_size(image);
  index_unfold_init(&app->unfold, size.w, size.h, cx, cy, cx, cy);
  app->unfold_image = image;
  app->unfold_start_ms = prv_now();
  app->unfold_only = unfold_only;
  app->unfold_flying = false;
  prv_run_frames(app);
}

//! Drops the `drop` oldest entries; animations follow the ones they hold.
static void prv_drop(IndexApp *app, int drop) {
  IndexStore *store = app->store;
  memmove(&store->items[0], &store->items[drop], (store->count - drop) * sizeof(IndexItem));
  store->count -= drop;
  int *const held[] = {&app->lift_item, &app->fade_item, &app->reveal_item, &app->landing_item};
  for (size_t i = 0; i < ARRAY_LENGTH(held); i++) {
    if (*held[i] >= 0) {
      *held[i] = *held[i] >= drop ? *held[i] - drop : -1;
    }
  }
}

// Drops the oldest entries past capacity, keeping what was on screen in place.
static void prv_trim(IndexApp *app) {
  IndexStore *store = app->store;
  if (store->count < INDEX_CAPACITY) {
    return;
  }
  const int drop = store->count - (INDEX_CAPACITY - 1);
  const int16_t before = app->content_height;
  prv_drop(app, drop);
  const int16_t offset = app->offset;
  index_feed_relayout(app);
  app->offset = index_layout_clamp(offset - (before - app->content_height), app->content_height,
                                   &app->metrics);
}

static int prv_push(IndexApp *app, const IndexItem *item) {
  IndexStore *store = app->store;
  if (store->count == (int)ARRAY_LENGTH(store->items)) {
    prv_drop(app, 1);
  }
  store->items[store->count] = *item;
  return store->count++;
}

void index_feed_listen(IndexApp *app, bool recording) {
  prv_trim(app);
  app->phase = IndexPhaseListening;
  app->phase_start_ms = prv_now();
  app->listen_recording = recording;
  app->cancellable = false;
  app->open_done = false;
  app->pill_inset = recording ? X_SPACE : 0;
  app->wave_half = -1;
  memset(app->levels, 0, sizeof(app->levels));
  index_feed_scroll_to(app, prv_max_offset(app), true);
  prv_run_frames(app);
}

void index_feed_push_level(IndexApp *app, uint8_t level) {
  memmove(app->levels, app->levels + 1, INDEX_WAVE_BARS - 1);
  app->levels[INDEX_WAVE_BARS - 1] = level;
  prv_dirty(app);
}

void index_feed_recording_stopped(IndexApp *app) {
  app->cancellable = false;
  prv_dirty(app);
}

void index_feed_cancel_listening(IndexApp *app, const char *notice) {
  if (app->phase != IndexPhaseListening) {
    return;
  }
  if (notice && *notice) {
    index_feed_show_notice(app, notice);
  }
  prv_set_idle(app);
}

void index_feed_heard(IndexApp *app, const char *question) {
  if (app->phase != IndexPhaseListening) {
    return;
  }
  const char *p = question;
  while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') {
    p++;
  }
  if (!*p) {
    index_feed_cancel_listening(app, "I didn't catch that. Try again?");
    return;
  }
  // The question goes on the page at once, hidden while the pill lifts into its place.
  IndexItem *query = &app->store->answer; // staging: the answer slot is free until ANSWER
  query->type = IndexItemQuery;
  query->widget = IndexWidgetNone;
  index_feed_set_text(query, question);
  index_feed_size_item(app, query);
  query->shade = 0;
  query->text_shade = 0;
  app->lift_item = prv_push(app, query);
  index_feed_relayout(app);
  const IndexItem *item = &app->store->items[app->lift_item];

  const uint32_t elapsed = prv_now() - app->phase_start_ms;
  int16_t pill[3];
  index_dock_pill(app->open_done ? 1024 : index_open_q10(elapsed), app->pill_inset, pill);
  const int16_t end = prv_max_offset(app);
  const int16_t top = item->y - end;
  app->lift = (IndexLift){
    .x = pill[0],
    .w = pill[1],
    .radius = pill[2],
    .top = BUBBLE_Y - BUBBLE_RADIUS - RAISE,
    .bottom = BUBBLE_Y + BUBBLE_RADIUS - RAISE,
    .half = app->wave_half,
    .to_x = item->x,
    .to_w = item->w,
    .to_top = top,
    .to_bottom = top + item->h,
    .to_radius = PILL_RADIUS,
  };
  index_lift_frame(&app->lift, 0, &app->lift_frame);
  index_feed_stop_scroll(app);
  app->lift_scroll_from = app->offset;
  app->lift_scroll_to = end;
  app->store->answer_ready = false;
  app->cancellable = false;
  app->phase = IndexPhaseLifting;
  app->phase_start_ms = prv_now();
  prv_run_frames(app);
}

static void prv_start_thinking(IndexApp *app, uint64_t now) {
  app->phase = IndexPhaseThinking;
  app->think_start_ms = now;
  app->cube_stage = CubeOpening;
  app->cube_stage_ms = now;
  app->cube_stop = false;
  app->cube_frame_index = -1;
}

static void prv_lift_done(IndexApp *app, uint64_t now) {
  // The bubble takes the pill's place; its words fade in as Index thinks.
  app->store->items[app->lift_item].shade = 255;
  app->fade_item = app->lift_item;
  app->fade_start_ms = now;
  prv_start_thinking(app, now);
}

static void prv_finish_turn(IndexApp *app) {
  app->landing_item = -1;
  app->phase = IndexPhaseRegrowing;
  if (app->mic) {
    prv_unfold_start(app, app->mic, DOCK_X, BUBBLE_Y, true);
  } else {
    prv_set_idle(app);
  }
}

//! The answer goes under its question and rises into place as it darkens in; a flying icon
//! lands in its cutout.
static void prv_land_result(IndexApp *app, uint64_t now) {
  IndexStore *store = app->store;
  index_feed_size_item(app, &store->answer);
  store->answer.shade = 0;
  store->answer.rise = RISE;
  store->answer_ready = false;
  const int index = prv_push(app, &store->answer);
  index_feed_relayout(app);
  // A jump: scrolling under the flight would move it off its target.
  prv_scroll(app, prv_rest_offset(app, index), IndexScrollEase, 0);
  const IndexItem *item = &store->items[index];
  const int16_t icon_top = item->y - app->offset + item->card - 1 - ICON_ABOVE;
  if (app->unfold_image && icon_top + ICON_SIZE > DOCK_TOP) {
    app->unfold_image = nullptr; // a card taller than the page: no flight below it
  }
  if (app->unfold_image) {
    index_unfold_retarget(&app->unfold, item->x, icon_top, ICON_SIZE, ICON_SIZE);
    app->landing_item = index;
  }
  app->reveal_item = index;
  app->reveal_start_ms = now;
  prv_save_history(app);
  if (!app->unfold_image) {
    prv_finish_turn(app);
  }
}

//! The cube has folded away: a card's icon unfolds in the dock, then flies into the card.
static void prv_thinking_done(IndexApp *app, uint64_t now) {
  app->phase = IndexPhaseAnswering;
  if (app->cube_frame) {
    gbitmap_destroy(app->cube_frame);
    app->cube_frame = nullptr;
  }
  const IndexItem *answer = &app->store->answer;
  GDrawCommandImage *dock = answer->type == IndexItemCard ? app->docks[answer->widget] : nullptr;
  if (dock) {
    prv_unfold_start(app, dock, DOCK_X, BUBBLE_Y, false);
  } else {
    prv_land_result(app, now);
  }
}

void index_feed_answered(IndexApp *app) {
  if (app->phase == IndexPhaseThinking || app->phase == IndexPhaseLifting) {
    app->store->answer_ready = true;
    prv_run_frames(app);
  } else if (app->phase == IndexPhaseListening) {
    // No question came first: the answer lands on its own.
    app->phase = IndexPhaseAnswering;
    prv_land_result(app, prv_now());
  }
}

void index_feed_failed(IndexApp *app, const char *message) {
  if (app->phase == IndexPhaseListening) {
    index_feed_cancel_listening(app, message);
    return;
  }
  IndexItem *answer = &app->store->answer;
  answer->type = IndexItemReply;
  answer->widget = IndexWidgetNone;
  snprintf(answer->text, sizeof(answer->text), "Sorry, %s.",
           (message && *message) ? message : "something went wrong");
  index_utf8_trim(answer->text);
  index_feed_answered(app);
}

void index_feed_set_turns(IndexApp *app, bool latest) {
  IndexStore *store = app->store;
  const int turns = MIN(store->staged_count, INDEX_FEED_TURNS);
  store->count = 2 * turns;
  memcpy(store->items, store->staged, store->count * sizeof(IndexItem));
  for (int i = 0; i < store->count; i++) {
    index_feed_size_item(app, &store->items[i]);
  }
  app->fade_item = app->reveal_item = app->landing_item = -1;
  index_feed_relayout(app);
  prv_scroll(app, latest ? prv_rest_offset(app, store->count - 1) : prv_max_offset(app),
             IndexScrollEase, 0);
  prv_save_history(app);
}

// Frames
////////////////////////////////////////////////////////////////////////////////

static void prv_listening_tick(IndexApp *app, uint64_t now) {
  const uint32_t elapsed = now - app->phase_start_ms;
  if (elapsed >= INDEX_OPEN_MS) {
    app->open_done = true;
    app->wave_half = WAVE_HALF;
    // The X shows while the mic records, once the pill has opened.
    app->cancellable = app->listen_recording && app->recording;
    return;
  }
  // Each bar comes in once the ripple reaches it and the pill's edge is past it.
  int16_t pill[3];
  index_dock_pill(index_open_q10(elapsed), app->pill_inset, pill);
  const int16_t inside = pill[1] / 2 - REVEAL_MARGIN;
  for (int bar = app->wave_half + 1; bar <= WAVE_HALF; bar++) {
    if (elapsed < (uint32_t)(INDEX_RIPPLE_DELAY + bar * INDEX_RIPPLE_STAGGER) ||
        bar * DIVIDER_PITCH + 1 > inside) {
      break;
    }
    app->wave_half = bar;
  }
}

static void prv_cube_tick(IndexApp *app, uint64_t now) {
  // The cube turns at least THINK_MIN_MS.
  if (app->store->answer_ready && now - app->think_start_ms >= THINK_MIN_MS) {
    app->cube_stop = true;
  }
  const uint32_t elapsed = now - app->cube_stage_ms;
  const uint32_t duration = app->cube_stage == CubeLoop ? LOOP_MS : MORPH_MS + REVEAL_MS;
  if (elapsed < duration) {
    return;
  }
  if (app->cube_stage == CubeClosing) {
    prv_thinking_done(app, now);
    return;
  }
  app->cube_stage = app->cube_stop ? CubeClosing : CubeLoop;
  app->cube_stage_ms = now;
}

static void prv_unfold_tick(IndexApp *app, uint64_t now) {
  const uint32_t elapsed = now - app->unfold_start_ms;
  if (!app->unfold_only && !app->unfold_flying && elapsed >= INDEX_UNFOLD_MS + INDEX_HOLD_MS) {
    app->unfold_flying = true;
    const GDrawCommandImage *flying = app->unfold_image;
    prv_land_result(app, now);
    if (app->unfold_image != flying) {
      return; // the flight was cancelled and the mic's regrow took its place
    }
  }
  const uint32_t total =
      app->unfold_only ? INDEX_UNFOLD_MS : INDEX_UNFOLD_MS + INDEX_HOLD_MS + INDEX_FLY_MS;
  if (!app->unfold_image || elapsed < total) {
    return;
  }
  app->unfold_image = nullptr;
  if (app->phase == IndexPhaseRegrowing) {
    prv_set_idle(app);
  } else {
    prv_finish_turn(app);
  }
}

static void prv_tick(IndexApp *app, uint64_t now) {
  IndexItem *items = app->store->items;
  if (app->phase == IndexPhaseListening && !app->open_done) {
    prv_listening_tick(app, now);
  }
  if (app->phase == IndexPhaseLifting) {
    const int32_t progress = prv_progress(app->phase_start_ms, now, INDEX_LIFT_MS);
    index_lift_frame(&app->lift, progress, &app->lift_frame);
    app->offset = app->lift_scroll_from +
                  (app->lift_scroll_to - app->lift_scroll_from) * app->lift_frame.lead / NMAX;
    if (progress >= NMAX) {
      prv_lift_done(app, now);
    }
  }
  if (app->fade_item >= 0) {
    // In three steps.
    const int32_t progress = prv_progress(app->fade_start_ms, now, FADE_MS);
    items[app->fade_item].text_shade = progress < NMAX / 3       ? 85
                                       : progress < NMAX * 2 / 3 ? 170
                                                                 : 255;
    if (progress >= NMAX) {
      app->fade_item = -1;
    }
  }
  if (app->phase == IndexPhaseThinking) {
    prv_cube_tick(app, now);
  }
  if (app->unfold_image) {
    prv_unfold_tick(app, now);
  }
  if (app->reveal_item >= 0) {
    const int32_t linear = prv_progress(app->reveal_start_ms, now, RISE_MS);
    const int32_t progress = animation_timing_curve(linear, AnimationCurveEaseOut);
    IndexItem *item = &items[app->reveal_item];
    item->rise = RISE - RISE * progress / NMAX;
    item->shade = progress < NMAX / 3 ? 85 : progress < NMAX * 2 / 3 ? 170 : 255;
    if (linear >= NMAX) {
      app->reveal_item = -1;
    }
  }
}

static bool prv_animating(IndexApp *app) {
  return (app->phase == IndexPhaseListening && !app->open_done) ||
         app->phase == IndexPhaseLifting || app->phase == IndexPhaseThinking || app->unfold_image ||
         app->fade_item >= 0 || app->reveal_item >= 0;
}

static void prv_frame(void *data) {
  IndexApp *app = data;
  app->frame_timer = nullptr;
  prv_tick(app, prv_now());
  prv_dirty(app);
  if (prv_animating(app)) {
    prv_run_frames(app);
  }
}

// Drawing
////////////////////////////////////////////////////////////////////////////////

static void prv_text(IndexApp *app, GContext *ctx, const char *text, GColor color, int16_t x,
                     int16_t y, int16_t width) {
  graphics_context_set_text_color(ctx, color);
  graphics_draw_text(ctx, text, app->font, GRect(x, y, width, TEXT_MAX_HEIGHT),
                     GTextOverflowModeWordWrap, GTextAlignmentLeft, nullptr);
}

//! A thin outline, its top edge darker.
static void prv_frame_top(GContext *ctx, GRect rect, uint8_t shade) {
  // A PDC leaves the stroke width at its last command's.
  graphics_context_set_stroke_width(ctx, 1);
  graphics_context_set_stroke_color(ctx, prv_ink(MIN(shade, 170)));
  graphics_draw_round_rect(ctx, &rect, RADIUS);
  graphics_context_set_stroke_color(ctx, prv_ink(shade));
  graphics_draw_line(ctx, GPoint(rect.origin.x + 7, rect.origin.y),
                     GPoint(rect.origin.x + rect.size.w - 8, rect.origin.y));
}

//! A copy in RAM: system resources are mapped straight from flash, which can't be written.
static GDrawCommandImage *prv_load_writable(uint32_t resource_id) {
  GDrawCommandImage *mapped = gdraw_command_image_create_with_resource(resource_id);
  GDrawCommandImage *copy = mapped ? gdraw_command_image_clone(mapped) : nullptr;
  gdraw_command_image_destroy(mapped);
  return copy;
}

static bool prv_recolor(GDrawCommand *command, uint32_t index, void *context) {
  gdraw_command_set_stroke_color(command, *(GColor *)context);
  return true;
}

//! A tail in its bubble's outline colour, recoloured only when that changes.
static void prv_draw_tail(GContext *ctx, GDrawCommandImage *tail, GColor *current, GColor color,
                          GPoint at) {
  if (!tail) {
    return;
  }
  if (!gcolor_equal(*current, color)) {
    gdraw_command_list_iterate(gdraw_command_image_get_command_list(tail), prv_recolor, &color);
    *current = color;
  }
  gdraw_command_image_draw(ctx, tail, at);
}

static void prv_draw_bubble(IndexApp *app, GContext *ctx, const IndexItem *item, int16_t y) {
  if (!item->shade) {
    return;
  }
  const GRect rect = GRect(item->x, y, item->w, item->h);
  prv_frame_top(ctx, rect, item->shade);
  const GColor border = prv_ink(MIN(item->shade, 170));
  if (item->type == IndexItemQuery) {
    prv_draw_tail(ctx, app->query_tail, &app->query_tail_color, border,
                  GPoint(item->x + item->w - 10, y + item->h - 10));
  } else {
    prv_draw_tail(ctx, app->tail, &app->tail_color, border, GPoint(item->x - 5, y + item->h - 10));
  }
  if (item->text_shade) {
    prv_text(app, ctx, item->text, prv_ink(item->text_shade), item->x + 8,
             y + 1 + INDEX_BUBBLE_TEXT_GAP - app->metrics.text_top, prv_text_width(item->type));
  }
}

static void prv_draw_card(IndexApp *app, GContext *ctx, int index, const IndexItem *item,
                          int16_t y) {
  if (!item->shade) {
    return;
  }
  prv_frame_top(ctx, GRect(item->x, y, item->w, item->card), item->shade);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &GRect(item->x, y + item->card - CUT_HEIGHT, CUT_WIDTH, CUT_HEIGHT));
  // Once revealed and landed. In an Up / Down step the edge facing the travel leads.
  if (item->shade == 255 && index != app->landing_item) {
    const int16_t rest = item->y + item->card - 1 - ICON_ABOVE;
    int16_t span[2] = {rest - app->offset, rest - app->offset + ICON_SIZE};
    if (app->stepping) {
      index_icon_span(rest, ICON_SIZE, app->scroll_from, app->scroll_to, app->step_progress, span);
    }
    index_dock_draw_pdc(app, ctx, app->icons[item->widget],
                        GRect(item->x, span[0], ICON_SIZE, span[1] - span[0]), -1);
  }
  prv_text(app, ctx, item->text, prv_ink(item->shade), item->x + CARD_TEXT_INSET,
           y + 1 + INDEX_CARD_TEXT_GAP - app->metrics.text_top, prv_text_width(IndexItemCard));
}

static void prv_draw_scroll_bar(IndexApp *app, GContext *ctx) {
  const int16_t header = app->metrics.header_height;
  const int16_t visible = DOCK_TOP - header;
  const int16_t page = app->content_height - header;
  const int16_t max = prv_max_offset(app);
  if (page <= visible || max <= 0) {
    return;
  }
  const int16_t track = visible - 20;
  const int16_t height = MAX(12, track * visible / page);
  const int16_t top = header + 10 + app->offset * (track - height) / max;
  graphics_context_set_fill_color(ctx, GColorDarkGray);
  graphics_fill_round_rect(ctx, &GRect(LEFT + 2, top, 2, height), 1, GCornersAll);
}

static void prv_update_proc(Layer *layer, GContext *ctx) {
  IndexApp *app = index_app();
  const IndexStore *store = app->store;
  const int16_t header = app->metrics.header_height;
  graphics_context_set_antialiased(ctx, true);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &layer->bounds);

  for (int i = 0; i < store->count; i++) {
    const IndexItem *item = &store->items[i];
    const int16_t y = item->y - app->offset + item->rise;
    if (y + item->h + TAIL_BELOW <= header || y >= DOCK_TOP) {
      continue;
    }
    if (item->type == IndexItemCard) {
      prv_draw_card(app, ctx, i, item, y);
    } else {
      prv_draw_bubble(app, ctx, item, y);
    }
  }

  index_dock_draw(app, ctx);
  index_dock_draw_over(app, ctx);

  // The header over the page's top
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &GRect(0, 0, WIDTH, header));
  const bool extra_large = header - HEADER_TOP == 28;
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, app->clock, app->clock_font,
                     GRect(0, HEADER_TOP + (extra_large ? -6 : -2), WIDTH, header),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);
  graphics_context_set_stroke_width(ctx, 1);
  graphics_context_set_stroke_color(ctx, GColorDarkGray);
  graphics_draw_line(ctx, GPoint(LEFT + 8, header - 1), GPoint(LEFT + COLUMN - 8, header - 1));
  if (app->bar_visible) {
    prv_draw_scroll_bar(app, ctx);
  }

  // A notice: Index's bubble, filled, over the page's bottom.
  if (app->notice[0]) {
    const int16_t width = prv_text_width(IndexItemReply);
    const GSize size = prv_measure(app, app->notice, width);
    const int lines = MAX(1, (size.h + app->metrics.line_height / 2) / app->metrics.line_height);
    const int16_t h = prv_bubble_height(app, lines);
    const GRect rect = GRect(LEFT + MARGIN, DOCK_TOP - h - MARGIN, COLUMN - BUBBLE_INSET, h);
    graphics_context_set_fill_color(ctx, GColorWhite);
    graphics_fill_round_rect(ctx, &rect, RADIUS, GCornersAll);
    prv_frame_top(ctx, rect, 255);
    prv_draw_tail(ctx, app->tail, &app->tail_color, GColorDarkGray,
                  GPoint(rect.origin.x - 5, rect.origin.y + h - 10));
    prv_text(app, ctx, app->notice, GColorBlack, rect.origin.x + 8,
             rect.origin.y + 1 + INDEX_BUBBLE_TEXT_GAP - app->metrics.text_top, width);
  }
}

// Hit tests
////////////////////////////////////////////////////////////////////////////////

bool index_feed_hit_dock(IndexApp *app, GPoint p) {
  return p.y >= BAR_TOP || (p.y >= BUBBLE_Y - BUBBLE_RADIUS && p.x >= DOCK_X - BUBBLE_RADIUS &&
                            p.x < DOCK_X + BUBBLE_RADIUS);
}

bool index_feed_hit_cancel(IndexApp *app, GPoint p) {
  return app->cancellable && ABS(p.x - X_CENTER) <= X_RADIUS + TAP_SLOP &&
         ABS(p.y - (BUBBLE_Y - RAISE)) <= X_RADIUS + TAP_SLOP;
}

// Setup
////////////////////////////////////////////////////////////////////////////////

void index_feed_init(IndexApp *app) {
  // A step smaller than the system's body text: more of an answer fits.
  const PreferredContentSize size = preferred_content_size();
  const bool extra_large = size >= PreferredContentSizeExtraLarge;
  int16_t text_top = 10, descender = 4;
  const char *font_key = FONT_KEY_GOTHIC_24;
  if (extra_large) {
    font_key = FONT_KEY_GOTHIC_28;
  } else if (size <= PreferredContentSizeMedium) {
    font_key = FONT_KEY_GOTHIC_18;
    text_top = 7;
    descender = 3;
  }
  app->font = fonts_get_system_font(font_key);
  app->clock_font = fonts_get_system_font(extra_large ? FONT_KEY_GOTHIC_24 : FONT_KEY_GOTHIC_18);
  const int16_t one = prv_measure(app, "A", 100).h;
  app->metrics = (IndexMetrics){
    .header_height = HEADER_TOP + (extra_large ? 28 : 20),
    .dock_top = DOCK_TOP,
    .line_height = prv_measure(app, "A\nA", 100).h - one,
    .text_top = text_top,
    .text_descender = descender,
  };

  // The tails are recoloured to their bubble's outline before they are drawn.
  app->tail = prv_load_writable(RESOURCE_ID_INDEX_BUBBLE_TAIL);
  app->query_tail = prv_load_writable(RESOURCE_ID_INDEX_QUERY_TAIL);
  app->tail_color = app->query_tail_color = GColorClear;
  app->mic = gdraw_command_image_create_with_resource(RESOURCE_ID_INDEX_MIC_SMALL);
  app->icons[IndexWidgetBeeper] =
      gdraw_command_image_create_with_resource(RESOURCE_ID_INDEX_BEEPER_MEDIUM);
  app->icons[IndexWidgetReminder] =
      gdraw_command_image_create_with_resource(RESOURCE_ID_INDEX_REMINDER_MEDIUM);
  index_dock_init(app);
  app->cube_frame_index = -1;
  app->fade_item = app->reveal_item = app->landing_item = app->lift_item = -1;

  layer_init(&app->layer, &app->window.layer.bounds);
  layer_set_update_proc(&app->layer, prv_update_proc);
  layer_add_child(&app->window.layer, &app->layer);
  index_feed_refresh_time(app);
  // The page as it was, until the phone's feed replaces it.
  prv_load_history(app);
  index_feed_relayout(app);
  app->offset = prv_rest_offset(app, app->store->count - 1);
}

void index_feed_deinit(IndexApp *app) {
  Animation *scroll = app->scroll;
  app->scroll = nullptr;
  animation_unschedule(scroll);
  app_timer_cancel(app->frame_timer);
  app_timer_cancel(app->notice_timer);
  app_timer_cancel(app->bar_timer);
  index_dock_deinit(app);
  gdraw_command_image_destroy(app->tail);
  gdraw_command_image_destroy(app->query_tail);
  gdraw_command_image_destroy(app->mic);
  for (size_t i = 0; i < ARRAY_LENGTH(app->icons); i++) {
    gdraw_command_image_destroy(app->icons[i]);
  }
  layer_deinit(&app->layer);
}

#endif
