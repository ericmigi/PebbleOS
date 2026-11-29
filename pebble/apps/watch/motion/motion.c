/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "motion.h"

#include <pbl/kernel/time.h>
#include <pbl/util/trig.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/app_timer.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/gtypes.h>
#include <applib/ui/app_window_stack.h>
#include <applib/ui/window.h>
#include <process_state/app_state/app_state.h>

// A watchface that never rests, for judging animation on an e-paper panel: a box that slides,
// a hand that sweeps a turn every ten seconds and a row of cells of which one moves on with
// every frame. No text, so no grey pass holds its frames back.

#define FRAME_MS 33
#define SWEEP_MS 10000
#define CELLS    8

typedef struct {
  Window window;
  uint32_t frame;
  int64_t start_ms;
  int64_t next_ms;
} MotionData;

static void prv_update(Layer *layer, GContext *ctx) {
  MotionData *data = app_state_get_user_data();
  const GRect bounds = layer->bounds;
  const int16_t w = bounds.size.w;
  const int16_t h = bounds.size.h;
  const uint32_t elapsed = (uint32_t)(pbl_realtime_ms() - data->start_ms);

  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &bounds);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_context_set_stroke_color(ctx, GColorBlack);

  // The box: there and back across the top in four seconds
  const int16_t box = w / 6;
  const int16_t span = w - box;
  const uint32_t phase = elapsed % 4000U;
  const int16_t travel = (int16_t)((phase < 2000U ? phase : 4000U - phase) * span / 2000U);
  graphics_fill_rect(ctx, &GRect(travel, h / 16, box, box));

  // The hand, on a dial of twelve ticks
  const GPoint centre = GPoint(w / 2, h / 2);
  const int16_t radius = (int16_t)(w * 3 / 8);
  for (int tick = 0; tick < 12; tick++) {
    const int32_t angle = TRIG_MAX_ANGLE * tick / 12;
    const GPoint outer = GPoint(centre.x + (int16_t)(sin_lookup(angle) * radius / TRIG_MAX_RATIO),
                                centre.y - (int16_t)(cos_lookup(angle) * radius / TRIG_MAX_RATIO));
    graphics_fill_rect(ctx, &GRect(outer.x - 2, outer.y - 2, 4, 4));
  }
  const int32_t angle = (int32_t)((uint64_t)(elapsed % SWEEP_MS) * TRIG_MAX_ANGLE / SWEEP_MS);
  const int16_t reach = radius - 8;
  const GPoint tip = GPoint(centre.x + (int16_t)(sin_lookup(angle) * reach / TRIG_MAX_RATIO),
                            centre.y - (int16_t)(cos_lookup(angle) * reach / TRIG_MAX_RATIO));
  graphics_context_set_stroke_width(ctx, 3);
  graphics_draw_line(ctx, centre, tip);
  graphics_fill_circle(ctx, centre, 5);

  // The cells: the filled one moves on with every frame, the others stay outlines
  const int16_t cell = w / (CELLS + 2);
  const int16_t top = h - h / 16 - cell;
  graphics_context_set_stroke_width(ctx, 1);
  for (unsigned i = 0; i < CELLS; i++) {
    const GRect rect = GRect(cell + (int16_t)i * cell + 2, top, cell - 4, cell - 4);
    if (i == data->frame % CELLS) {
      graphics_fill_rect(ctx, &rect);
    } else {
      graphics_draw_rect(ctx, &rect);
    }
  }
}

static void prv_frame(void *unused) {
  MotionData *data = app_state_get_user_data();
  data->frame++;
  layer_mark_dirty(&data->window.layer);

  // Frames keep to their schedule whatever drawing one takes; a late one does not push the rest
  const int64_t now = (int64_t)pbl_realtime_ms();
  data->next_ms += FRAME_MS;
  if (data->next_ms <= now) {
    data->next_ms = now + 1;
  }
  app_timer_register((uint32_t)(data->next_ms - now), prv_frame, nullptr);
}

static void prv_main(void) {
  MotionData *data = app_zalloc_check(sizeof(MotionData));
  app_state_set_user_data(data);
  data->start_ms = (int64_t)pbl_realtime_ms();
  data->next_ms = data->start_ms + FRAME_MS;

  Window *window = &data->window;
  window_init(window, WINDOW_NAME("Motion"));
  window_set_fullscreen(window, true);
  layer_set_update_proc(&window->layer, prv_update);
  app_window_stack_push(window, false /* animated */);

  app_timer_register(FRAME_MS, prv_frame, nullptr);
  app_event_loop();
}

const PebbleProcessMd *motion_face_get_app_info(void) {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          // UUID: 6d7a4c1e-93b5-4f0a-8e27-51c0d2ab7f36
          .uuid =
              {0x6d, 0x7a, 0x4c, 0x1e, 0x93, 0xb5, 0x4f, 0x0a, 0x8e, 0x27, 0x51, 0xc0, 0xd2, 0xab,
               0x7f, 0x36},
          .main_func = prv_main,
          .process_type = ProcessTypeWatchface,
        },
    .name = "Motion",
  };
  return (const PebbleProcessMd *)&s_app_md;
}
