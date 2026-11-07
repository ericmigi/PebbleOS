/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_geometry.h"
#include "index_private.h"

#include <pbl/kernel/time.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>

#include <applib/graphics/gdraw_command.h>
#include <applib/graphics/gdraw_command_list.h>
#include <applib/graphics/gdraw_command_transforms.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/graphics_circle.h>
#include <resource/resource_ids.auto.h>

_Static_assert(RESOURCE_ID_INDEX_THINKING_80 == RESOURCE_ID_INDEX_THINKING_00 + 80,
               "thinking frames must be consecutive");

// The mic is hidden once squashed this flat (of 1024).
#define SQUASH_HIDDEN 922

static uint32_t prv_elapsed(uint64_t since) {
  return pbl_uptime_ms() - since;
}

// Scaled art
////////////////////////////////////////////////////////////////////////////////

typedef struct {
  const IndexUnfold *unfold;
  uint32_t elapsed;
} StrokeContext;

static bool prv_stroke(GDrawCommand *command, uint32_t index, void *context) {
  const StrokeContext *s = context;
  gdraw_command_set_stroke_width(
      command, index_unfold_stroke(s->unfold, gdraw_command_get_stroke_width(command), s->elapsed));
  return true;
}

void index_dock_draw_pdc(IndexApp *app, GContext *ctx, GDrawCommandImage *image, GRect box,
                         int32_t unfold_ms) {
  if (!image || box.size.w <= 0 || box.size.h <= 0) {
    return;
  }
  const GSize size = gdraw_command_image_get_bounds_size(image);
  if (gsize_equal(&size, &box.size) && unfold_ms < 0) {
    gdraw_command_image_draw(ctx, image, box.origin);
    return;
  }
  if (!app->scratch || !gdraw_command_image_copy(app->scratch, app->scratch_size, image)) {
    return;
  }
  GDrawCommandList *list = gdraw_command_image_get_command_list(app->scratch);
  gdraw_command_list_scale(list, size, box.size);
  if (unfold_ms >= 0) {
    StrokeContext s = {.unfold = &app->unfold, .elapsed = unfold_ms};
    gdraw_command_list_iterate(list, prv_stroke, &s);
  }
  gdraw_command_image_draw(ctx, app->scratch, box.origin);
}

static void prv_draw_unfold(IndexApp *app, GContext *ctx) {
  const uint32_t elapsed = prv_elapsed(app->unfold_start_ms);
  int16_t x[2], y[2];
  index_unfold_span(&app->unfold, 0, elapsed, x);
  index_unfold_span(&app->unfold, 1, elapsed, y);
  index_dock_draw_pdc(app, ctx, app->unfold_image, GRect(x[0], y[0], x[1] - x[0], y[1] - y[0]),
                      elapsed);
}

// The pill and the waveform
////////////////////////////////////////////////////////////////////////////////

void index_dock_pill(int32_t open, int16_t inset, int16_t out[3]) {
  const int16_t left = DOCK_X - BUBBLE_RADIUS;
  const int16_t size = 2 * BUBBLE_RADIUS;
  out[0] = left - (left - DIVIDER_LEFT - inset) * open / 1024;
  out[1] = size + (DIVIDER_WIDTH - inset - size) * open / 1024;
  out[2] = BUBBLE_RADIUS - (BUBBLE_RADIUS - PILL_RADIUS) * open / 1024;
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

//! Bars from the middle out to `half` either side, on rows `top` and `top + 1`, growing up and
//! down; `elapsed` >= 0 adds the opening ripple.
static void prv_draw_bars(IndexApp *app, GContext *ctx, int16_t top, int half, int32_t elapsed) {
  const int first = app->listen_recording ? FIRST_BAR : 0;
  graphics_context_set_fill_color(ctx, GColorWhite);
  for (int i = MAX(first, WAVE_HALF - half); i <= WAVE_HALF + half; i++) {
    const int16_t bump = elapsed >= 0 ? index_ripple_bump(ABS(i - WAVE_HALF), elapsed) : 0;
    const int16_t reach = MIN(BAR_REACH, BAR_REACH * app->levels[i] / 255 + bump);
    graphics_fill_rect(
        ctx, &GRect(WAVE_LEFT + i * DIVIDER_PITCH, top - reach, BAR_WIDTH, 2 + 2 * reach));
  }
}

static void prv_draw_listening(IndexApp *app, GContext *ctx) {
  const uint32_t elapsed = prv_elapsed(app->phase_start_ms);
  const int32_t open = app->open_done ? 1024 : index_open_q10(elapsed);
  int16_t pill[3];
  index_dock_pill(open, app->pill_inset, pill);
  const int16_t y = BUBBLE_Y - RAISE;
  if (open < 1024) {
    prv_draw_divider(ctx);
  }
  graphics_context_set_fill_color(ctx, GColorVividCerulean);
  graphics_fill_round_rect(ctx, &GRect(pill[0], y - BUBBLE_RADIUS, pill[1], 2 * BUBBLE_RADIUS),
                           pill[2], GCornersAll);
  if (app->cancellable) {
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
  if (app->wave_half >= 0) {
    prv_draw_bars(app, ctx, BAR_TOP - RAISE, app->wave_half,
                  app->open_done ? -1 : (int32_t)elapsed);
  }
  // The mic squashing over the bars, a little wider as it goes.
  const int32_t squash = index_squash_q10(elapsed);
  if (squash < SQUASH_HIDDEN) {
    const int16_t w = MIC_WIDTH * (4096 + squash) / 4096;
    const int16_t h = MIC_HEIGHT * (1024 - squash) / 1024;
    index_dock_draw_pdc(app, ctx, app->mic, GRect(DOCK_X - w / 2, y - h / 2, w, h), -1);
  }
}

// The cube
////////////////////////////////////////////////////////////////////////////////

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
  const uint32_t elapsed = prv_elapsed(app->cube_stage_ms);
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

// The dock
////////////////////////////////////////////////////////////////////////////////

void index_dock_draw(IndexApp *app, GContext *ctx) {
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &GRect(0, DOCK_TOP, WIDTH, HEIGHT - DOCK_TOP));
  if (app->phase == IndexPhaseListening) {
    prv_draw_listening(app, ctx);
    return;
  }
  prv_draw_divider(ctx);
  if (app->phase == IndexPhaseThinking) {
    prv_draw_cube(app, ctx);
  } else if (app->phase == IndexPhaseIdle || app->phase == IndexPhaseRegrowing) {
    graphics_context_set_fill_color(ctx, GColorVividCerulean);
    graphics_fill_circle(ctx, GPoint(DOCK_X, BUBBLE_Y), BUBBLE_RADIUS);
    if (app->phase == IndexPhaseRegrowing && app->unfold_image) {
      prv_draw_unfold(app, ctx);
    } else {
      index_dock_draw_pdc(
          app, ctx, app->mic,
          GRect(DOCK_X - MIC_WIDTH / 2, BUBBLE_Y - MIC_HEIGHT / 2, MIC_WIDTH, MIC_HEIGHT), -1);
    }
  }
}

void index_dock_draw_over(IndexApp *app, GContext *ctx) {
  if (app->phase == IndexPhaseLifting) {
    const IndexLiftFrame *f = &app->lift_frame;
    graphics_context_set_fill_color(ctx, GColorVividCerulean);
    graphics_fill_round_rect(ctx, &GRect(f->x, f->top, f->w, f->bottom - f->top), f->radius,
                             GCornersAll);
    if (f->half >= 0) {
      prv_draw_bars(app, ctx, ((f->top + f->bottom) >> 1) - 1, f->half, -1);
    }
  } else if (app->phase == IndexPhaseAnswering && app->unfold_image) {
    prv_draw_unfold(app, ctx);
  }
}

// Setup
////////////////////////////////////////////////////////////////////////////////

void index_dock_init(IndexApp *app) {
  app->docks[IndexWidgetBeeper] =
      gdraw_command_image_create_with_resource(RESOURCE_ID_INDEX_BEEPER_DOCK);
  app->docks[IndexWidgetReminder] =
      gdraw_command_image_create_with_resource(RESOURCE_ID_INDEX_REMINDER_DOCK);
  // Room to scale any of the art into.
  GDrawCommandImage *const art[] = {app->mic, app->icons[IndexWidgetBeeper],
                                    app->icons[IndexWidgetReminder], app->docks[IndexWidgetBeeper],
                                    app->docks[IndexWidgetReminder]};
  for (size_t i = 0; i < ARRAY_LENGTH(art); i++) {
    if (art[i]) {
      app->scratch_size = MAX(app->scratch_size, gdraw_command_image_get_data_size(art[i]));
    }
  }
  app->scratch = app->scratch_size ? app_malloc(app->scratch_size) : nullptr;
}

void index_dock_deinit(IndexApp *app) {
  for (size_t i = 0; i < ARRAY_LENGTH(app->docks); i++) {
    gdraw_command_image_destroy(app->docks[i]);
  }
  app_free(app->scratch);
  if (app->cube_frame) {
    gbitmap_destroy(app->cube_frame);
  }
}

#endif
