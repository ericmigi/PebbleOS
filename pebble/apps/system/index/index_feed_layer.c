/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_private.h"

#include <stdio.h>
#include <string.h>

#include <pbl/kernel/time.h>
#include <pbl/services/clock.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>

#include <applib/graphics/gdraw_command.h>
#include <applib/graphics/gdraw_command_list.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/graphics_circle.h>
#include <applib/graphics/text.h>
#include <applib/preferred_content_size.h>
#include <applib/ui/animation_interpolate.h>
#include <resource/resource_ids.auto.h>

// The page is Emery's 200 px column; on round it is centred, under a header pushed down, above a
// taller dock, so it sits in the circle's inscribed square.
#define WIDTH  PBL_DISPLAY_WIDTH
#define HEIGHT PBL_DISPLAY_HEIGHT
// Tall enough for the longest reply the phone sends.
#define TEXT_MAX_HEIGHT 4000
#if PBL_ROUND
#define COLUMN        220
#define HEADER_TOP    20
#define BAR_HEIGHT    38
#define BANNER_HEIGHT 36
#else
#define COLUMN        200
#define HEADER_TOP    0
#define BAR_HEIGHT    29
#define BANNER_HEIGHT (WIDTH >= 200 ? 38 : 30)
#endif
#define LEFT ((WIDTH - COLUMN) / 2)

// The dock: 45 dots of divider, the mic's bubble on it, a bar below.
#define BAR_TOP       (HEIGHT - BAR_HEIGHT)
#define DOCK_TOP      (BAR_TOP - 20)
#define DIVIDER_DOTS  45
#define DIVIDER_PITCH 4
#define DIVIDER_DOT   2
#define DIVIDER_SIDE  15
#define DIVIDER_WIDTH ((DIVIDER_DOTS - 1) * DIVIDER_PITCH + DIVIDER_DOT)
#define DIVIDER_LEFT  ((WIDTH - DIVIDER_WIDTH) / 2)
#define DOCK_X        (WIDTH / 2)
#define BUBBLE_Y      (BAR_TOP + 1)
#define BUBBLE_RADIUS 18
#define PILL_RADIUS   12
// While recording, the system's Listening banner covers the bottom: the pill rises clear of it.
#define RAISE MAX(0, BUBBLE_Y + BUBBLE_RADIUS - (HEIGHT - BANNER_HEIGHT) + 1)

// The waveform: the divider's middle 31 dots as bars, reaching 13 rows each way.
#define BAR_WIDTH     2
#define BAR_REACH     13
#define WAVE_HALF     (INDEX_WAVE_BARS / 2)
#define WAVE_LEFT     (DIVIDER_LEFT + ((DIVIDER_DOTS - INDEX_WAVE_BARS) / 2) * DIVIDER_PITCH)
#define REVEAL_MARGIN 9
// The X left of the pill drops the recording; the pill gives up its room.
#define X_RADIUS 14
#define X_SPACE  (2 * X_RADIUS + 8)
#define X_CENTER (DIVIDER_LEFT + X_RADIUS)
#define X_ARM    5
#define TAP_SLOP 8
#define OPEN_MS  300

// Entries: replies at the left with a tail, questions at the right with theirs.
#define MARGIN       12
#define BUBBLE_INSET 20
#define CARD_MARGIN  6
#define RADIUS       7
// A card's bottom-left corner is cut away for its 36 px icon, which rises 15 px above the
// bottom edge and hangs below it.
#define CUT_WIDTH       40
#define CUT_HEIGHT      19
#define ICON_ABOVE      15
#define ICON_BELOW      (36 - 1 - ICON_ABOVE)
#define CARD_TEXT_INSET 10
#define TAIL_BELOW      3

#define NOTICE_MS   3500
#define BAR_SHOW_MS 500
#define SCROLL_MS   250
#define FRAME_MS    40

// The cube: a dot morphs into a square, the square unfolds into a turning cube; stopped, it
// folds back and closes into a dot. Radii in 1/256 px.
#define DOT_Q8            256
#define SQUARE_Q8         4992
#define POP_Q8            6077
#define MORPH_MS          240
#define REVEAL_MS         240
#define TURN_MS           380
#define MOVE_MS           480
#define LOOP_MS           (MOVE_MS * 4)
#define REVEAL_LAST_FRAME 12
#define TURN_LAST_FRAME   16
#define CUBE_HALF         25
#define THINK_MIN_MS      800

enum {
  CubeOpening,
  CubeLoop,
  CubeClosing
};

_Static_assert(RESOURCE_ID_INDEX_THINKING_80 == RESOURCE_ID_INDEX_THINKING_00 + 80,
               "thinking frames must be consecutive");

static uint64_t prv_now(void) {
  return pbl_uptime_ms();
}

static void prv_dirty(IndexApp *app) {
  layer_mark_dirty(&app->layer);
}

// Sizing
////////////////////////////////////////////////////////////////////////////////

static int16_t prv_text_width(IndexItemType type) {
  return type == IndexItemCard ? COLUMN - 2 * CARD_MARGIN - 2 * CARD_TEXT_INSET
                               : COLUMN - BUBBLE_INSET - 16;
}

static GSize prv_measure(IndexApp *app, const char *text, int16_t width) {
  return app_graphics_text_layout_get_content_size(text, app->font, GRect(0, 0, width, TEXT_MAX_HEIGHT),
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

// Scrolling
////////////////////////////////////////////////////////////////////////////////

static void prv_hide_bar(void *data) {
  IndexApp *app = data;
  app->bar_timer = nullptr;
  app->bar_visible = false;
  prv_dirty(app);
}

static void prv_show_bar(IndexApp *app) {
  app->bar_visible = true;
  if (app->bar_timer) {
    app_timer_reschedule(app->bar_timer, BAR_SHOW_MS);
  } else {
    app->bar_timer = app_timer_register(BAR_SHOW_MS, prv_hide_bar, app);
  }
}

static void prv_scroll_update(Animation *animation, const AnimationProgress progress) {
  IndexApp *app = index_app();
  app->offset = app->scroll_moook ? interpolate_moook(progress, app->scroll_from, app->scroll_to)
                                  : interpolate_int16(progress, app->scroll_from, app->scroll_to);
  prv_dirty(app);
}

static const AnimationImplementation s_scroll_impl = {.update = prv_scroll_update};

static void prv_scroll(IndexApp *app, int16_t offset, bool animated, bool moook) {
  animation_unschedule(app->scroll);
  app->scroll = nullptr;
  offset = index_layout_clamp(offset, app->content_height, &app->metrics);
  if (!animated || offset == app->offset) {
    app->offset = offset;
    prv_dirty(app);
    return;
  }
  app->scroll_from = app->offset;
  app->scroll_to = offset;
  app->scroll_moook = moook;
  app->scroll = animation_create();
  if (!app->scroll) {
    app->offset = offset;
    prv_dirty(app);
    return;
  }
  animation_set_implementation(app->scroll, &s_scroll_impl);
  animation_set_duration(app->scroll, moook ? interpolate_moook_duration() : SCROLL_MS);
  animation_set_curve(app->scroll, moook ? AnimationCurveLinear : AnimationCurveEaseInOut);
  animation_schedule(app->scroll);
}

void index_feed_scroll_to(IndexApp *app, int16_t offset, bool animated) {
  prv_scroll(app, offset, animated, false);
}

bool index_feed_step(IndexApp *app, bool down) {
  const int16_t from = animation_is_scheduled(app->scroll) ? app->scroll_to : app->offset;
  int16_t stop;
  if (!index_layout_next_stop(app->store->items, app->store->count, app->content_height, from, down,
                              &app->metrics, &stop)) {
    return false;
  }
  prv_show_bar(app);
  prv_scroll(app, stop, true, true);
  return true;
}

void index_feed_scroll_by_drag(IndexApp *app, int16_t offset) {
  prv_show_bar(app);
  prv_scroll(app, offset, false, false);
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
  clock_copy_time_string(app->clock, sizeof(app->clock));
  prv_dirty(app);
}

// A turn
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
  if (app->cube_frame) {
    gbitmap_destroy(app->cube_frame);
    app->cube_frame = nullptr;
  }
  prv_dirty(app);
  index_protocol_turn_idle(app);
}

// Drops the oldest entries to leave room for a turn, keeping what is on screen in place.
static void prv_trim(IndexApp *app) {
  IndexStore *store = app->store;
  const int drop = store->count - (INDEX_CAPACITY - 2);
  if (drop <= 0) {
    return;
  }
  const int16_t before = app->content_height;
  memmove(&store->items[0], &store->items[drop], (store->count - drop) * sizeof(IndexItem));
  store->count -= drop;
  const int16_t offset = app->offset;
  index_feed_relayout(app);
  app->offset = index_layout_clamp(offset - (before - app->content_height), app->content_height,
                                   &app->metrics);
}

void index_feed_listen(IndexApp *app, bool recording) {
  prv_trim(app);
  app->phase = IndexPhaseListening;
  app->phase_start_ms = prv_now();
  app->cancellable = recording;
  app->pill_inset = recording ? X_SPACE : 0;
  memset(app->levels, 0, sizeof(app->levels));
  index_feed_scroll_to(app, index_layout_max_offset(app->content_height, &app->metrics), true);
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
  if (notice) {
    index_feed_show_notice(app, notice);
  }
  prv_set_idle(app);
}

static void prv_push(IndexApp *app, const IndexItem *item) {
  IndexStore *store = app->store;
  if (store->count == INDEX_CAPACITY) {
    memmove(&store->items[0], &store->items[1], (INDEX_CAPACITY - 1) * sizeof(IndexItem));
    store->count--;
  }
  store->items[store->count++] = *item;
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
  IndexItem *query = &app->store->answer; // staging: the answer slot is free until ANSWER
  query->type = IndexItemQuery;
  query->widget = IndexWidgetNone;
  index_feed_set_text(query, question);
  index_feed_size_item(app, query);
  prv_push(app, query);
  index_feed_relayout(app);
  index_feed_scroll_to(app, index_layout_max_offset(app->content_height, &app->metrics), true);
  app->store->answer_ready = false;
  app->phase = IndexPhaseThinking;
  app->phase_start_ms = prv_now();
  app->cube_stage = CubeOpening;
  app->cube_stage_ms = app->phase_start_ms;
  app->cube_stop = false;
  app->cube_frame_index = -1;
  prv_run_frames(app);
}

static void prv_land_answer(IndexApp *app) {
  IndexStore *store = app->store;
  store->answer_ready = false;
  index_feed_size_item(app, &store->answer);
  prv_push(app, &store->answer);
  index_feed_relayout(app);
  index_feed_scroll_to(app,
                       index_layout_rest_offset(store->items, store->count, store->count - 1,
                                                app->content_height, &app->metrics),
                       false);
  prv_set_idle(app);
}

void index_feed_answered(IndexApp *app) {
  if (app->phase == IndexPhaseThinking) {
    app->store->answer_ready = true;
  } else if (app->phase == IndexPhaseListening) {
    // No question came first: the answer lands on its own.
    prv_land_answer(app);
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
  index_feed_relayout(app);
  index_feed_scroll_to(app,
                       latest
                           ? index_layout_rest_offset(store->items, store->count, store->count - 1,
                                                      app->content_height, &app->metrics)
                           : index_layout_max_offset(app->content_height, &app->metrics),
                       false);
}

// Frames: the pill opening and the cube
////////////////////////////////////////////////////////////////////////////////

static void prv_cube_tick(IndexApp *app, uint64_t now) {
  if (app->store->answer_ready && now - app->phase_start_ms >= THINK_MIN_MS) {
    app->cube_stop = true;
  }
  const uint32_t elapsed = now - app->cube_stage_ms;
  const uint32_t duration = app->cube_stage == CubeLoop ? LOOP_MS : MORPH_MS + REVEAL_MS;
  if (elapsed < duration) {
    return;
  }
  if (app->cube_stage == CubeClosing) {
    prv_land_answer(app);
    return;
  }
  app->cube_stage = app->cube_stop ? CubeClosing : CubeLoop;
  app->cube_stage_ms = now;
}

static void prv_frame(void *data) {
  IndexApp *app = data;
  app->frame_timer = nullptr;
  const uint64_t now = prv_now();
  if (app->phase == IndexPhaseThinking) {
    prv_cube_tick(app, now);
  }
  prv_dirty(app);
  if (app->phase == IndexPhaseThinking ||
      (app->phase == IndexPhaseListening && now - app->phase_start_ms < OPEN_MS)) {
    prv_run_frames(app);
  }
}

// Drawing
////////////////////////////////////////////////////////////////////////////////

static void prv_text(IndexApp *app, GContext *ctx, const char *text, int16_t x, int16_t y,
                     int16_t width) {
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, text, app->font, GRect(x, y, width, TEXT_MAX_HEIGHT),
                     GTextOverflowModeWordWrap, GTextAlignmentLeft, nullptr);
}

static void prv_frame_top(GContext *ctx, GRect rect, int16_t radius) {
  // A PDC leaves the stroke width at its last command's.
  graphics_context_set_stroke_width(ctx, 1);
  graphics_context_set_stroke_color(ctx, GColorDarkGray);
  graphics_draw_round_rect(ctx, &rect, radius);
  graphics_context_set_stroke_color(ctx, GColorBlack);
  graphics_draw_line(ctx, GPoint(rect.origin.x + 7, rect.origin.y),
                     GPoint(rect.origin.x + rect.size.w - 8, rect.origin.y));
}

static void prv_draw_bubble(IndexApp *app, GContext *ctx, const IndexItem *item, int16_t y,
                            bool fill) {
  const GRect rect = GRect(item->x, y, item->w, item->h);
  if (fill) {
    graphics_context_set_fill_color(ctx, GColorWhite);
    graphics_fill_round_rect(ctx, &rect, RADIUS, GCornersAll);
  }
  prv_frame_top(ctx, rect, RADIUS);
  if (item->type == IndexItemQuery) {
    gdraw_command_image_draw(ctx, app->query_tail,
                             GPoint(item->x + item->w - 10, y + item->h - 10));
  } else {
    gdraw_command_image_draw(ctx, app->tail, GPoint(item->x - 5, y + item->h - 10));
  }
  prv_text(app, ctx, item->text, item->x + 8, y + 1 + INDEX_BUBBLE_TEXT_GAP - app->metrics.text_top,
           prv_text_width(item->type));
}

static void prv_draw_card(IndexApp *app, GContext *ctx, const IndexItem *item, int16_t y) {
  prv_frame_top(ctx, GRect(item->x, y, item->w, item->card), RADIUS);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &GRect(item->x, y + item->card - CUT_HEIGHT, CUT_WIDTH, CUT_HEIGHT));
  GDrawCommandImage *icon = app->icons[item->widget];
  if (icon) {
    gdraw_command_image_draw(ctx, icon, GPoint(item->x, y + item->card - 1 - ICON_ABOVE));
  }
  prv_text(app, ctx, item->text, item->x + CARD_TEXT_INSET,
           y + 1 + INDEX_CARD_TEXT_GAP - app->metrics.text_top, prv_text_width(IndexItemCard));
}

static void prv_draw_divider(GContext *ctx) {
  graphics_context_set_fill_color(ctx, GColorDarkGray);
  for (int i = 0; i < DIVIDER_SIDE; i++) {
    graphics_fill_rect(ctx,
                       &GRect(DIVIDER_LEFT + i * DIVIDER_PITCH, BAR_TOP, DIVIDER_DOT, DIVIDER_DOT));
    graphics_fill_rect(ctx, &GRect(DIVIDER_LEFT + (DIVIDER_DOTS - 1 - i) * DIVIDER_PITCH, BAR_TOP,
                                   DIVIDER_DOT, DIVIDER_DOT));
  }
}

//! 0..1024 of the way open, overshooting a little (ease-out-back).
static int32_t prv_open(IndexApp *app) {
  const int32_t t = MIN(prv_now() - app->phase_start_ms, OPEN_MS) * 1024 / OPEN_MS;
  const int32_t u = t - 1024;
  return 1024 + 2 * (u * u / 1024) * u / 1024 + u * u / 1024;
}

static void prv_draw_listening(IndexApp *app, GContext *ctx) {
  const int32_t open = prv_open(app);
  const int16_t inset = app->pill_inset;
  const int16_t closed_left = DOCK_X - BUBBLE_RADIUS;
  const int16_t left = closed_left - (closed_left - DIVIDER_LEFT - inset) * open / 1024;
  const int16_t width =
      2 * BUBBLE_RADIUS + (DIVIDER_WIDTH - inset - 2 * BUBBLE_RADIUS) * open / 1024;
  const int16_t radius = BUBBLE_RADIUS - (BUBBLE_RADIUS - PILL_RADIUS) * MIN(open, 1024) / 1024;
  const int16_t y = BUBBLE_Y - RAISE;
  if (open < 1024) {
    prv_draw_divider(ctx);
  }
  graphics_context_set_fill_color(ctx, GColorVividCerulean);
  graphics_fill_round_rect(ctx, &GRect(left, y - BUBBLE_RADIUS, width, 2 * BUBBLE_RADIUS), radius,
                           GCornersAll);
  if (app->cancellable && open >= 1024) {
    graphics_context_set_fill_color(ctx, GColorDarkGray);
    graphics_fill_circle(ctx, GPoint(X_CENTER, y), X_RADIUS);
    graphics_context_set_stroke_color(ctx, GColorWhite);
    graphics_context_set_stroke_width(ctx, 2);
    graphics_draw_line(ctx, GPoint(X_CENTER - X_ARM, y - X_ARM),
                       GPoint(X_CENTER + X_ARM, y + X_ARM));
    graphics_draw_line(ctx, GPoint(X_CENTER - X_ARM, y + X_ARM),
                       GPoint(X_CENTER + X_ARM, y - X_ARM));
    graphics_context_set_stroke_width(ctx, 1);
  }
  // Bars come in as the pill's edge passes them.
  const int16_t inside = width / 2 - REVEAL_MARGIN;
  const int16_t top = BAR_TOP - RAISE;
  graphics_context_set_fill_color(ctx, GColorWhite);
  for (int i = 0; i < INDEX_WAVE_BARS; i++) {
    const int16_t x = WAVE_LEFT + i * DIVIDER_PITCH;
    if (x < left + REVEAL_MARGIN || ABS(i - WAVE_HALF) * DIVIDER_PITCH + 1 > inside) {
      continue;
    }
    const int16_t reach = BAR_REACH * app->levels[i] / 255;
    graphics_fill_rect(ctx, &GRect(x, top - reach, BAR_WIDTH, 2 + 2 * reach));
  }
}

//! The morph: a rounded square with a 2 px outline.
static void prv_draw_ring(GContext *ctx, int32_t radius_q8, int32_t corner_q8) {
  if (radius_q8 > POP_Q8) {
    return;
  }
  const int16_t radius = (radius_q8 + 128) >> 8;
  const int16_t corner = MIN(radius, (corner_q8 + 128) >> 8);
  if (radius <= 0) {
    return;
  }
  const int16_t inner = radius - 2;
  const GPoint c = GPoint(DOCK_X, BUBBLE_Y);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_round_rect(ctx, &GRect(c.x - radius, c.y - radius, 2 * radius, 2 * radius), corner,
                           GCornersAll);
  if (inner > 0) {
    graphics_context_set_fill_color(ctx, GColorWhite);
    graphics_fill_round_rect(ctx, &GRect(c.x - inner, c.y - inner, 2 * inner, 2 * inner),
                             MAX(0, corner - 2), GCornersAll);
  }
}

//! Smoothstep from `start` to `end` over the morph.
static int32_t prv_morph(int32_t start, int32_t end, uint32_t elapsed) {
  if (elapsed >= MORPH_MS) {
    return end;
  }
  const int64_t p = elapsed * 1024 / MORPH_MS;
  const int64_t eased = (p * p * (3072 - 2 * p) + 524288) / 1048576;
  return start + (int32_t)((end - start) * eased / 1024);
}

static void prv_draw_cube(IndexApp *app, GContext *ctx) {
  const uint32_t elapsed = prv_now() - app->cube_stage_ms;
  int index;
  if (app->cube_stage == CubeOpening) {
    if (elapsed < MORPH_MS) {
      prv_draw_ring(ctx, prv_morph(DOT_Q8, SQUARE_Q8, elapsed), prv_morph(DOT_Q8, 0, elapsed));
      return;
    }
    index = MIN(REVEAL_LAST_FRAME, (elapsed - MORPH_MS) * REVEAL_LAST_FRAME / REVEAL_MS);
  } else if (app->cube_stage == CubeClosing) {
    if (elapsed >= REVEAL_MS) {
      const uint32_t t = elapsed - REVEAL_MS;
      prv_draw_ring(ctx, prv_morph(SQUARE_Q8, DOT_Q8, t), prv_morph(0, DOT_Q8, t));
      return;
    }
    index = REVEAL_LAST_FRAME - elapsed * REVEAL_LAST_FRAME / REVEAL_MS;
  } else {
    const uint32_t t = MIN(elapsed, LOOP_MS - 1);
    const int step = MIN(TURN_LAST_FRAME, (t % MOVE_MS) * TURN_LAST_FRAME / TURN_MS);
    index = REVEAL_LAST_FRAME + 1 + (t / MOVE_MS) * (TURN_LAST_FRAME + 1) + step;
  }
  // One frame's bitmap at a time.
  if (index != app->cube_frame_index) {
    if (app->cube_frame) {
      gbitmap_destroy(app->cube_frame);
    }
    app->cube_frame = gbitmap_create_with_resource(RESOURCE_ID_INDEX_THINKING_00 + index);
    app->cube_frame_index = index;
  }
  if (app->cube_frame) {
    graphics_context_set_compositing_mode(ctx, GCompOpSet);
    graphics_draw_bitmap_in_rect(
        ctx, app->cube_frame,
        &GRect(DOCK_X - CUBE_HALF, BUBBLE_Y - CUBE_HALF, 2 * CUBE_HALF, 2 * CUBE_HALF));
    graphics_context_set_compositing_mode(ctx, GCompOpAssign);
  }
}

static void prv_draw_dock(IndexApp *app, GContext *ctx) {
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &GRect(0, DOCK_TOP, WIDTH, HEIGHT - DOCK_TOP));
  if (app->phase == IndexPhaseListening) {
    prv_draw_listening(app, ctx);
    return;
  }
  prv_draw_divider(ctx);
  if (app->phase == IndexPhaseThinking) {
    prv_draw_cube(app, ctx);
    return;
  }
  graphics_context_set_fill_color(ctx, GColorVividCerulean);
  graphics_fill_circle(ctx, GPoint(DOCK_X, BUBBLE_Y), BUBBLE_RADIUS);
  if (app->mic) {
    gdraw_command_image_draw(ctx, app->mic, GPoint(DOCK_X - 10, BUBBLE_Y - 14));
  }
}

static void prv_draw_scroll_bar(IndexApp *app, GContext *ctx) {
  const int16_t header = app->metrics.header_height;
  const int16_t visible = DOCK_TOP - header;
  const int16_t page = app->content_height - header;
  const int16_t max = index_layout_max_offset(app->content_height, &app->metrics);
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
    const int16_t y = item->y - app->offset;
    if (y + item->h + TAIL_BELOW <= header || y >= DOCK_TOP) {
      continue;
    }
    if (item->type == IndexItemCard) {
      prv_draw_card(app, ctx, item, y);
    } else {
      prv_draw_bubble(app, ctx, item, y, false);
    }
  }

  // The header over the page's top
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &GRect(0, 0, WIDTH, header));
  const bool extra_large = header - HEADER_TOP == 28;
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, app->clock, app->clock_font,
                     GRect(0, HEADER_TOP + (extra_large ? -6 : -2), WIDTH, header),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, nullptr);
  graphics_context_set_stroke_color(ctx, GColorDarkGray);
  graphics_draw_line(ctx, GPoint(LEFT + 8, header - 1), GPoint(LEFT + COLUMN - 8, header - 1));
  if (app->bar_visible) {
    prv_draw_scroll_bar(app, ctx);
  }

  prv_draw_dock(app, ctx);

  // A notice: Index's bubble, filled, over the page's bottom.
  if (app->notice[0]) {
    const int16_t width = prv_text_width(IndexItemReply);
    const GSize size = prv_measure(app, app->notice, width);
    const int lines = MAX(1, (size.h + app->metrics.line_height / 2) / app->metrics.line_height);
    const int16_t h = prv_bubble_height(app, lines);
    const GRect rect = GRect(LEFT + MARGIN, DOCK_TOP - h - MARGIN, COLUMN - BUBBLE_INSET, h);
    graphics_context_set_fill_color(ctx, GColorWhite);
    graphics_fill_round_rect(ctx, &rect, RADIUS, GCornersAll);
    prv_frame_top(ctx, rect, RADIUS);
    gdraw_command_image_draw(ctx, app->tail, GPoint(rect.origin.x - 5, rect.origin.y + h - 10));
    prv_text(app, ctx, app->notice, rect.origin.x + 8,
             rect.origin.y + 1 + INDEX_BUBBLE_TEXT_GAP - app->metrics.text_top, width);
  }
}

// Hit tests
////////////////////////////////////////////////////////////////////////////////

bool index_feed_hit_dock(IndexApp *app, GPoint p) {
  return p.y >= BAR_TOP || (p.y >= BUBBLE_Y - BUBBLE_RADIUS && ABS(p.x - DOCK_X) < BUBBLE_RADIUS);
}

bool index_feed_hit_cancel(IndexApp *app, GPoint p) {
  return app->cancellable && ABS(p.x - X_CENTER) <= X_RADIUS + TAP_SLOP &&
         ABS(p.y - (BUBBLE_Y - RAISE)) <= X_RADIUS + TAP_SLOP;
}

// Setup
////////////////////////////////////////////////////////////////////////////////

static bool prv_recolor(GDrawCommand *command, uint32_t index, void *context) {
  gdraw_command_set_stroke_color(command, GColorDarkGray);
  return true;
}

static GDrawCommandImage *prv_tail(uint32_t resource_id) {
  GDrawCommandImage *image = gdraw_command_image_create_with_resource(resource_id);
  if (image) {
    gdraw_command_list_iterate(gdraw_command_image_get_command_list(image), prv_recolor, nullptr);
  }
  return image;
}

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

  app->tail = prv_tail(RESOURCE_ID_INDEX_BUBBLE_TAIL);
  app->query_tail = prv_tail(RESOURCE_ID_INDEX_QUERY_TAIL);
  app->mic = gdraw_command_image_create_with_resource(RESOURCE_ID_INDEX_MIC_SMALL);
  app->icons[IndexWidgetBeeper] =
      gdraw_command_image_create_with_resource(RESOURCE_ID_INDEX_BEEPER_MEDIUM);
  app->icons[IndexWidgetReminder] =
      gdraw_command_image_create_with_resource(RESOURCE_ID_INDEX_REMINDER_MEDIUM);
  app->cube_frame_index = -1;

  layer_init(&app->layer, &app->window.layer.bounds);
  layer_set_update_proc(&app->layer, prv_update_proc);
  layer_add_child(&app->window.layer, &app->layer);
  index_feed_refresh_time(app);
  index_feed_relayout(app);
}

void index_feed_deinit(IndexApp *app) {
  animation_unschedule(app->scroll);
  app_timer_cancel(app->frame_timer);
  app_timer_cancel(app->notice_timer);
  app_timer_cancel(app->bar_timer);
  if (app->cube_frame) {
    gbitmap_destroy(app->cube_frame);
  }
  gdraw_command_image_destroy(app->tail);
  gdraw_command_image_destroy(app->query_tail);
  gdraw_command_image_destroy(app->mic);
  for (size_t i = 0; i < ARRAY_LENGTH(app->icons); i++) {
    gdraw_command_image_destroy(app->icons[i]);
  }
  layer_deinit(&app->layer);
}

#endif
