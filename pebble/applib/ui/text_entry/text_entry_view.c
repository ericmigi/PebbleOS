/* SPDX-License-Identifier: Apache-2.0 */

#include "text_entry_view.h"

#include "completion.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <pbl/util/misc.h>

#include <applib/fonts/fonts.h>
#include <applib/graphics/gcontext.h>
#include <applib/graphics/utf8.h>
#include <applib/touch_service.h>
#include <dt-bindings/input/input.h>
#include <kernel/text_entry.h>

#ifdef TEXT_ENTRY_VOICE
#include <applib/applib_malloc.auto.h>
#include <applib/connection_service.h>
#include <applib/voice/voice_window_private.h>
#include <syscall/syscall.h>
#endif

enum {
  SHIFT_LEFT = 1,
  SHIFT_RIGHT = 2,
  ALT = 4,
  SYM = 8,
  SHIFT = SHIFT_LEFT | SHIFT_RIGHT
};

struct key_character {
  uint16_t key;
  char letter;
  char symbol;
};

static const struct key_character s_layout[] = {
  {KEY_Q, 'q', '#'}, {KEY_W, 'w', '1'}, {KEY_E, 'e', '2'},  {KEY_R, 'r', '3'}, {KEY_T, 't', '('},
  {KEY_Y, 'y', ')'}, {KEY_U, 'u', '_'}, {KEY_I, 'i', '-'},  {KEY_O, 'o', '+'}, {KEY_P, 'p', '@'},
  {KEY_A, 'a', '*'}, {KEY_S, 's', '4'}, {KEY_D, 'd', '5'},  {KEY_F, 'f', '6'}, {KEY_G, 'g', '/'},
  {KEY_H, 'h', ':'}, {KEY_J, 'j', ';'}, {KEY_K, 'k', '\''}, {KEY_L, 'l', '"'}, {KEY_Z, 'z', '7'},
  {KEY_X, 'x', '8'}, {KEY_C, 'c', '9'}, {KEY_V, 'v', '?'},  {KEY_B, 'b', '!'}, {KEY_N, 'n', ','},
  {KEY_M, 'm', '.'},
};

static size_t prv_word_start(const TextEntryView *view) {
  size_t start = view->caret;
  while (start > 0 && view->text[start - 1] != ' ' && view->text[start - 1] != '\n') {
    start--;
  }
  return start;
}

static bool prv_word_end(const TextEntryView *view) {
  return view->caret == view->length || view->text[view->caret] == ' ' ||
         view->text[view->caret] == '\n';
}

static size_t prv_previous_char(const TextEntryView *view) {
  utf8_t *const start = (utf8_t *)view->text;
  utf8_t *previous = utf8_get_previous(start, start + view->caret);
  return previous ? (size_t)(previous - start) : view->caret - 1;
}

static size_t prv_next_char(const TextEntryView *view) {
  utf8_t *const start = (utf8_t *)view->text;
  utf8_t *next = utf8_get_next(start + view->caret);
  return next ? (size_t)(next - start) : view->caret + 1;
}

static bool prv_replace(TextEntryView *view, size_t start, const char *value, size_t length) {
  size_t result_length = view->length - (view->caret - start) + length;
  if (result_length >= view->capacity) {
    view->status = "Note is full";
    return false;
  }
  memmove(view->text + start + length, view->text + view->caret, view->length - view->caret + 1);
  if (length != 0) {
    memcpy(view->text + start, value, length);
  }
  view->length = result_length;
  view->caret = start + length;
  view->keep_typed_word = false;
  return true;
}

static void prv_refresh(TextEntryView *view) {
  size_t begin = prv_word_start(view);
  memset(view->suggestions, 0, sizeof(view->suggestions));
  if (!view->keep_typed_word && prv_word_end(view)) {
    text_entry_complete(view->text + begin, view->caret - begin, view->suggestions);
    if (view->suggestions[0] == NULL) {
      view->suggestions[0] = text_entry_correct(view->text + begin, view->caret - begin);
    }
  }
  view->selected = 0;
  layer_mark_dirty(&view->canvas);
}

static void prv_refresh_timer(void *context) {
  TextEntryView *view = context;
  view->refresh_timer = NULL;
  prv_refresh(view);
}

static void prv_schedule_refresh(TextEntryView *view) {
  if (!view->refresh_timer) {
    // Batch typing bursts so drawing cannot starve the app's input queue.
    view->refresh_timer = app_timer_register(60, prv_refresh_timer, view);
    if (!view->refresh_timer) {
      prv_refresh(view);
    }
  }
}

static void prv_flush_refresh(TextEntryView *view) {
  if (view->refresh_timer) {
    app_timer_cancel(view->refresh_timer);
    prv_refresh_timer(view);
  }
}

#ifdef TEXT_ENTRY_VOICE
static void prv_voice_cancel_timer(TextEntryView *view) {
  if (view->voice_timer) {
    app_timer_cancel(view->voice_timer);
    view->voice_timer = NULL;
  }
}

static void prv_voice_clear(TextEntryView *view) {
  prv_voice_cancel_timer(view);
  view->voice_session = VOICE_SESSION_ID_INVALID;
  view->voice_state = TextEntryVoiceIdle;
}

static void prv_voice_cancel(TextEntryView *view) {
  if (view->voice_state != TextEntryVoiceIdle) {
    sys_voice_cancel_dictation(view->voice_session);
    prv_voice_clear(view);
    layer_mark_dirty(&view->canvas);
  }
}

static void prv_voice_finish_recording(TextEntryView *view) {
  prv_voice_cancel_timer(view);
  view->voice_state = TextEntryVoiceTranscribing;
  sys_voice_stop_dictation(view->voice_session);
  layer_mark_dirty(&view->canvas);
}

static void prv_voice_timeout(void *context) {
  TextEntryView *view = context;
  view->voice_timer = NULL;
  prv_voice_finish_recording(view);
}

static bool prv_is_word_byte(unsigned char c) {
  return c >= 128 || isalnum(c);
}

static bool prv_at_sentence_start(const TextEntryView *view) {
  for (size_t i = view->caret; i > 0;) {
    const unsigned char c = view->text[--i];
    if (c == '\n' || !isspace(c)) {
      return strchr(".!?\n", c) != NULL;
    }
  }
  return true;
}

static const char *prv_voice_insert(TextEntryView *view, PebbleVoiceServiceEvent *event) {
  const size_t len = sys_voice_get_transcription_from_event(event, NULL, 0);
  if (!len) {
    return "No speech recognized";
  }
  if (len >= view->capacity - view->length) {
    return "Dictation doesn't fit";
  }
  char *buffer = applib_malloc(len + 3);
  if (!buffer) {
    return "Could not insert dictation";
  }

  char *text = buffer + 1;
  size_t size = sys_voice_get_transcription_from_event(event, text, len + 1);
  if (size != len || !utf8_is_valid_string(text)) {
    applib_free(buffer);
    return "Could not read dictation";
  }
  text_entry_sentence_case(text, prv_at_sentence_start(view));
  if (view->caret > 0 && prv_is_word_byte(view->text[view->caret - 1]) &&
      prv_is_word_byte(text[0])) {
    *--text = ' ';
    size++;
  }
  if (view->caret < view->length && prv_is_word_byte(view->text[view->caret]) &&
      !isspace((unsigned char)text[size - 1])) {
    text[size++] = ' ';
  }
  const bool inserted = prv_replace(view, view->caret, text, size);
  applib_free(buffer);
  return inserted ? NULL : "Dictation doesn't fit";
}

static void prv_voice_event(PebbleEvent *event, void *context) {
  TextEntryView *view = context;
  PebbleVoiceServiceEvent *voice = &event->voice_service;
  if (view->voice_state == TextEntryVoiceIdle || voice->session_id != view->voice_session) {
    return;
  }
  if (voice->type == VoiceEventTypeSessionSetup && voice->status == VoiceStatusSuccess) {
    view->voice_state = TextEntryVoiceRecording;
    view->voice_timer = app_timer_register(15000, prv_voice_timeout, view);
    if (!view->voice_timer) {
      prv_voice_cancel(view);
      view->status = "Could not start dictation";
    }
  } else if (voice->type == VoiceEventTypeSessionResult ||
             voice->type == VoiceEventTypeSessionSetup) {
    prv_voice_clear(view);
    if (voice->status == VoiceStatusSuccess && voice->data) {
      view->status = prv_voice_insert(view, voice);
    } else if (voice->status == VoiceStatusErrorDisabled) {
      view->status = "Enable voice on your phone";
    } else if (voice->status == VoiceStatusErrorConnectivity) {
      view->status = "Phone voice service unavailable";
    } else {
      view->status = "Dictation failed. Try again.";
    }
    prv_refresh(view);
  }
  layer_mark_dirty(&view->canvas);
}

static void prv_voice_focus(PebbleEvent *event, void *context) {
  if (!event->app_focus.in_focus) {
    prv_voice_cancel(context);
  }
}

static void prv_voice_toggle(TextEntryView *view) {
  switch (view->voice_state) {
    case TextEntryVoiceIdle:
      if (!connection_service_peek_pebble_app_connection()) {
        view->status = "Connect your phone for dictation";
        break;
      }
      view->voice_session = sys_voice_start_dictation(VoiceEndpointSessionTypeDictation);
      if (view->voice_session == VOICE_SESSION_ID_INVALID) {
        view->status = "Could not start dictation";
        break;
      }
      view->voice_state = TextEntryVoiceConnecting;
      break;
    case TextEntryVoiceRecording:
      prv_voice_finish_recording(view);
      break;
    case TextEntryVoiceConnecting:
      prv_voice_cancel(view);
      break;
    case TextEntryVoiceTranscribing:
      break;
  }
  layer_mark_dirty(&view->canvas);
}
#endif

static void prv_insert_space(TextEntryView *view, const char *chosen) {
  size_t begin = prv_word_start(view);
  size_t n = view->caret - begin;
  const char *candidate = chosen;
  char punctuation = '\0';
  if (candidate == NULL && !view->keep_typed_word && prv_word_end(view)) {
    size_t stem = n;
    if (stem > 0 && strchr(".,?!", view->text[view->caret - 1]) != NULL) {
      punctuation = view->text[view->caret - 1];
      stem--;
    }
    candidate = text_entry_correct(view->text + begin, stem);
  }
  if (candidate != NULL && n < sizeof(view->undo_word)) {
    char replacement[TEXT_ENTRY_WORD_MAX + 2];
    size_t len = strlen(candidate);
    memcpy(replacement, candidate, len);
    if (punctuation) {
      replacement[len++] = punctuation;
    }
    replacement[len] = ' ';
    memcpy(view->undo_word, view->text + begin, n);
    view->undo_word[n] = '\0';
    if (prv_replace(view, begin, replacement, len + 1)) {
      view->undo_caret = view->caret;
      view->undo_inserted = (uint8_t)(len + 1);
      view->status = "Backspace undoes correction";
      return;
    }
  }
  (void)prv_replace(view, view->caret, " ", 1);
}

static void prv_save(TextEntryView *view) {
  if (view->save(view->text, view->length, view->context)) {
    app_window_stack_pop(false);
  } else {
    view->status = "Could not save. Try again.";
    layer_mark_dirty(&view->canvas);
  }
}

static char prv_character(uint16_t code, uint8_t modifiers) {
  if (code == KEY_DOLLAR) {
    return '$';
  }
  if (code == KEY_MICMUTE && (modifiers & (ALT | SYM))) {
    return '0';
  }
  for (size_t i = 0; i < PBL_ARRAY_SIZE(s_layout); i++) {
    if (s_layout[i].key == code) {
      if (modifiers & (ALT | SYM)) {
        return s_layout[i].symbol;
      }
      return s_layout[i].letter - ((modifiers & SHIFT) ? 'a' - 'A' : 0);
    }
  }
  return '\0';
}

static uint8_t prv_modifier(uint16_t code) {
  switch (code) {
    case KEY_LEFTSHIFT:
      return SHIFT_LEFT;
    case KEY_RIGHTSHIFT:
      return SHIFT_RIGHT;
    case KEY_LEFTALT:
      return ALT;
    case KEY_LEFTMETA:
      return SYM;
    default:
      return 0;
  }
}

static void prv_next_suggestion(TextEntryView *view) {
  prv_flush_refresh(view);
  if (view->suggestions[0] != NULL) {
    view->selected = (view->selected + 1) % TEXT_ENTRY_CANDIDATES;
    if (!view->suggestions[view->selected]) {
      view->selected = 0;
    }
    layer_mark_dirty(&view->canvas);
  }
}

static void prv_key(PebbleEvent *event, void *context) {
  TextEntryView *view = context;
  if (event->text_entry_key.session != view->session) {
    return;
  }
  const uint16_t code = event->text_entry_key.code;
  const uint8_t modifier = prv_modifier(code);
  if (modifier) {
    if (event->text_entry_key.pressed) {
      view->modifiers |= modifier;
    } else {
      view->modifiers &= ~modifier;
    }
    layer_mark_dirty(&view->canvas);
    return;
  }
  if (!event->text_entry_key.pressed) {
    return;
  }
#ifdef TEXT_ENTRY_VOICE
  if (code == KEY_SPACE && (view->modifiers & SYM)) {
    view->status = NULL;
    view->undo_inserted = 0;
    prv_voice_toggle(view);
    return;
  }
  if (view->voice_state != TextEntryVoiceIdle) {
    if (code == KEY_BACKSPACE) {
      prv_voice_cancel(view);
    }
    return;
  }
#endif
  const bool undo = code == KEY_BACKSPACE && view->undo_inserted && view->caret == view->undo_caret;
  view->status = NULL;
  if (undo) {
    (void)prv_replace(view, view->caret - view->undo_inserted, view->undo_word,
                      strlen(view->undo_word));
    view->undo_inserted = 0;
    view->keep_typed_word = true;
    view->status = "Space keeps what you typed";
    prv_schedule_refresh(view);
    return;
  }
  view->undo_inserted = 0;
  if (code == KEY_SPACE && (view->modifiers & ALT)) {
    prv_next_suggestion(view);
    return;
  }
  if (code == KEY_ENTER && (view->modifiers & SHIFT)) {
    prv_save(view);
    return;
  }
  if (code == KEY_ENTER && (view->modifiers & ALT)) {
    prv_flush_refresh(view);
    if (view->suggestions[view->selected]) {
      prv_insert_space(view, view->suggestions[view->selected]);
    }
  } else if (code == KEY_SPACE) {
    prv_insert_space(view, NULL);
  } else if (code == KEY_ENTER) {
    (void)prv_replace(view, view->caret, "\n", 1);
  } else if (code == KEY_BACKSPACE && view->caret > 0) {
    (void)prv_replace(view, prv_previous_char(view), NULL, 0);
  } else if (code == KEY_J && (view->modifiers & SYM)) {
    if (view->caret > 0) {
      view->caret = prv_previous_char(view);
      view->keep_typed_word = false;
    }
  } else if (code == KEY_L && (view->modifiers & SYM)) {
    if (view->caret < view->length) {
      view->caret = prv_next_char(view);
      view->keep_typed_word = false;
    }
  } else {
    const char c = prv_character(code, view->modifiers);
    if (c == '\0') {
      return;
    }
    (void)prv_replace(view, view->caret, &c, 1);
  }
  prv_schedule_refresh(view);
}

static void prv_select(ClickRecognizerRef recognizer, void *context) {
  TextEntryView *view = context;
#ifdef TEXT_ENTRY_VOICE
  if (view->voice_state != TextEntryVoiceIdle) {
    return;
  }
#endif
  prv_flush_refresh(view);
  if (view->suggestions[view->selected]) {
    prv_insert_space(view, view->suggestions[view->selected]);
    prv_refresh(view);
  } else {
    prv_save(view);
  }
}

static void prv_cycle(ClickRecognizerRef recognizer, void *context) {
  prv_next_suggestion(context);
}

static void prv_clicks(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_select);
  window_single_click_subscribe(BUTTON_ID_UP, prv_cycle);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_cycle);
}

static void prv_draw_text(GContext *ctx, GFont font, const char *text, GRect box) {
  graphics_draw_text(ctx, text, font, box, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft,
                     NULL);
}

enum {
  EDITOR_TOP = 29,
  FOOTER_HEIGHT = 55,
  LINE_HEIGHT = 22,
  MARGIN = 7,
  MAX_LINE_BYTES = 240,
};

static unsigned prv_glyph_width(GContext *ctx, GFont font, uint8_t advance[128], utf8_t *text,
                                size_t *bytes) {
  utf8_t *next;
  const uint32_t codepoint = utf8_peek_codepoint(text, &next);
  *bytes = next ? (size_t)(next - text) : 1;
  if (codepoint >= 128) {
    return PBL_MAX(1, text_resources_get_glyph_horiz_advance(&ctx->font_cache, codepoint, font));
  }
  if (!advance[codepoint]) {
    advance[codepoint] =
        PBL_MAX(1, text_resources_get_glyph_horiz_advance(&ctx->font_cache, codepoint, font));
  }
  return advance[codepoint];
}

static size_t prv_line_end(const TextEntryView *view, size_t start, unsigned limit, GContext *ctx,
                           GFont font, uint8_t advance[128]) {
  unsigned used = 0;
  size_t end = start, break_at = start;
  while (end < view->length && view->text[end] != '\n') {
    const unsigned char c = view->text[end];
    size_t bytes;
    unsigned width = prv_glyph_width(ctx, font, advance, (utf8_t *)view->text + end, &bytes);
    if (end > start && (used + width > limit || end + bytes - start > MAX_LINE_BYTES)) {
      return break_at > start ? break_at : end;
    }
    used += width;
    end += bytes;
    if (c == ' ') {
      break_at = end;
    }
  }
  return end;
}

static size_t prv_next_line(const TextEntryView *view, size_t end) {
  return end < view->length && view->text[end] == '\n' ? end + 1 : end;
}

static bool prv_line_has_caret(const TextEntryView *view, size_t start, size_t end) {
  return view->caret >= start &&
         (view->caret < end || (view->caret == end && prv_next_line(view, end) != end) ||
          (view->caret == end && end == view->length));
}

static void prv_draw_editor(TextEntryView *view, GContext *ctx, int width, int height, GFont font) {
  const unsigned limit = PBL_CLAMP(width - 2 * MARGIN - 1, 1, 240);
  const unsigned rows = PBL_MAX(1, (height - EDITOR_TOP - FOOTER_HEIGHT) / LINE_HEIGHT);
  uint8_t advance[128] = {0};
  size_t start = 0, visible = 0;
  unsigned line = 0;
  while (start < view->caret) {
    size_t end = prv_line_end(view, start, limit, ctx, font, advance);
    if (prv_line_has_caret(view, start, end)) {
      break;
    }
    start = prv_next_line(view, end);
    if (++line >= rows) {
      visible = prv_next_line(view, prv_line_end(view, visible, limit, ctx, font, advance));
    }
  }
  for (unsigned row = 0; row < rows; row++) {
    const int y = EDITOR_TOP + row * LINE_HEIGHT;
    const size_t end = prv_line_end(view, visible, limit, ctx, font, advance);
    char line_text[MAX_LINE_BYTES + 1];
    const size_t length = end - visible;
    memcpy(line_text, view->text + visible, length);
    line_text[length] = '\0';
    prv_draw_text(ctx, font, line_text, GRect(MARGIN, y, limit + 1, LINE_HEIGHT));
    if (prv_line_has_caret(view, visible, end)) {
      int x = MARGIN;
      for (size_t i = visible; i < view->caret;) {
        size_t bytes;
        x += prv_glyph_width(ctx, font, advance, (utf8_t *)view->text + i, &bytes);
        i += bytes;
      }
      graphics_context_set_stroke_color(ctx, GColorBlack);
      graphics_draw_line(ctx, GPoint(x, y + 4), GPoint(x, y + LINE_HEIGHT - 2));
    }
    if (end == view->length) {
      break;
    }
    visible = prv_next_line(view, end);
  }
}

#ifdef TEXT_ENTRY_VOICE
static void prv_draw_voice(TextEntryView *view, GContext *ctx, GFont bold, GFont small, int top,
                           int width) {
  if (view->voice_state == TextEntryVoiceRecording) {
    graphics_fill_round_rect(ctx, &GRect(10, top + 4, 6, 9), 3, GCornersAll);
    graphics_draw_round_rect(ctx, &GRect(8, top + 7, 10, 9), 3);
    graphics_draw_line(ctx, GPoint(13, top + 15), GPoint(13, top + 19));
    graphics_draw_line(ctx, GPoint(10, top + 19), GPoint(16, top + 19));
    prv_draw_text(ctx, bold, "Recording", GRect(23, top + 1, width - 29, 20));
    prv_draw_text(ctx, small, "Sym+Space done   Backspace cancel",
                  GRect(6, top + 22, width - 12, 16));
  } else {
    const char *message =
        view->voice_state == TextEntryVoiceConnecting ? "Connecting to phone…" : "Transcribing…";
    prv_draw_text(ctx, bold, message, GRect(6, top + 1, width - 12, 20));
    prv_draw_text(ctx, small, "Backspace cancels", GRect(6, top + 22, width - 12, 16));
  }
}
#endif

static void prv_draw(Layer *layer, GContext *ctx) {
  TextEntryView *view = PBL_CONTAINER_OF(layer, TextEntryView, canvas);
  GRect bounds;
  layer_get_bounds(layer, &bounds);
  const GSize size = bounds.size;
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_18);
  GFont bold = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  GFont small = fonts_get_system_font(FONT_KEY_GOTHIC_14);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &bounds);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &GRect(0, 0, size.w, 24));
  graphics_context_set_text_color(ctx, GColorWhite);
  prv_draw_text(ctx, bold, view->title, GRect(7, 1, size.w - 14, 22));
  graphics_context_set_text_color(ctx, GColorBlack);
  prv_draw_editor(view, ctx, size.w, size.h, font);

  const int top = size.h - FOOTER_HEIGHT;
  graphics_context_set_stroke_color(ctx, GColorBlack);
  graphics_draw_line(ctx, GPoint(0, top), GPoint(size.w - 1, top));
#ifdef TEXT_ENTRY_VOICE
  if (view->voice_state != TextEntryVoiceIdle) {
    prv_draw_voice(view, ctx, bold, small, top, size.w);
    return;
  }
#endif
  for (unsigned i = 0; i < TEXT_ENTRY_CANDIDATES && view->suggestions[i]; i++) {
    const int width = size.w / TEXT_ENTRY_CANDIDATES;
    GRect cell = GRect(i * width, top + 1, width, 18);
    if (i == view->selected) {
      graphics_fill_rect(ctx, &cell);
      graphics_context_set_text_color(ctx, GColorWhite);
    } else {
      graphics_context_set_text_color(ctx, GColorBlack);
    }
    prv_draw_text(ctx, bold, view->suggestions[i],
                  GRect(cell.origin.x + 4, top + 1, width - 8, 18));
  }
  graphics_context_set_text_color(ctx, GColorBlack);
  const char *message = view->status;
  if (message == NULL) {
    message = view->modifiers & SHIFT ? "Shift  |  Enter saves"
              : view->modifiers & SYM ? "Symbols  |  J/L moves cursor"
              : view->modifiers & ALT ? "Symbols  |  Enter completes"
                                      : "Alt+Space next   Alt+Enter complete";
  }
  prv_draw_text(ctx, small, message, GRect(6, top + 22, size.w - 12, 16));
#ifdef TEXT_ENTRY_VOICE
  prv_draw_text(ctx, small, "Sym+Space voice   Shift+Enter saves",
                GRect(6, top + 38, size.w - 12, 16));
#else
  prv_draw_text(ctx, small, "Back cancels   Shift+Enter saves",
                GRect(6, top + 38, size.w - 12, 16));
#endif
}

static void prv_appear(Window *window) {
  TextEntryView *view = window_get_user_data(window);
  view->modifiers = 0;
  view->key_events = (EventServiceInfo){
    .type = PEBBLE_TEXT_ENTRY_KEY_EVENT,
    .handler = prv_key,
    .context = view,
  };
  event_service_client_subscribe(&view->key_events);
#ifdef TEXT_ENTRY_VOICE
  view->voice_events = (EventServiceInfo){
    .type = PEBBLE_VOICE_SERVICE_EVENT,
    .handler = prv_voice_event,
    .context = view,
  };
  view->voice_focus_events = (EventServiceInfo){
    .type = PEBBLE_APP_DID_CHANGE_FOCUS_EVENT,
    .handler = prv_voice_focus,
    .context = view,
  };
  event_service_client_subscribe(&view->voice_events);
  event_service_client_subscribe(&view->voice_focus_events);
#endif
  view->session = text_entry_begin();
}

static void prv_disappear(Window *window) {
  TextEntryView *view = window_get_user_data(window);
#ifdef TEXT_ENTRY_VOICE
  prv_voice_cancel(view);
  event_service_client_unsubscribe(&view->voice_events);
  event_service_client_unsubscribe(&view->voice_focus_events);
#endif
  if (view->refresh_timer) {
    app_timer_cancel(view->refresh_timer);
    view->refresh_timer = NULL;
  }
  text_entry_end(view->session);
  view->session = 0;
  event_service_client_unsubscribe(&view->key_events);
}

void text_entry_view_push(TextEntryView *view, const char *title, char *text, size_t capacity,
                          bool (*save)(const char *, size_t, void *), void *context) {
  *view = (TextEntryView){
    .title = title,
    .text = text,
    .capacity = capacity,
    .length = strlen(text),
    .caret = strlen(text),
    .save = save,
    .context = context,
  };
  window_init(&view->window, WINDOW_NAME("Text entry"));
  window_set_user_data(&view->window, view);
  window_set_window_handlers(&view->window, &(WindowHandlers){
                                              .appear = prv_appear,
                                              .disappear = prv_disappear,
                                            });
  window_set_touch_tap_requires_action_bar(&view->window, true);
  window_set_click_config_provider_with_context(&view->window, prv_clicks, view);
  GRect bounds;
  layer_get_bounds(window_get_root_layer(&view->window), &bounds);
  layer_init(&view->canvas, &bounds);
  layer_set_update_proc(&view->canvas, prv_draw);
  layer_add_child(window_get_root_layer(&view->window), &view->canvas);
  prv_refresh(view);
  app_window_stack_push(&view->window, false);
}
