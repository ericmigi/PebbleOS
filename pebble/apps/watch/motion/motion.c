/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "motion.h"

#include <pbl/kernel/time.h>
#include <pbl/services/clock.h>
#include <pbl/util/trig.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/app_timer.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/graphics_circle.h>
#include <applib/graphics/gtypes.h>
#include <applib/ui/app_window_stack.h>
#include <applib/ui/window.h>
#include <process_state/app_state/app_state.h>

// An analog clock that never rests, for judging animation on an e-paper panel: the time on
// three hands with the second hand sweeping, a moon and its satellite on a track around the
// dial, and under it the hours of the day and a bar the minute fills. Everything that moves
// travels: no pixel is turned back and forth where it stands. No text, so no grey pass holds
// the frames back.

// Thirty frames a second: matches fast e-paper scan cadence with room for the system
#define FRAME_MS     33
#define MOON_MS      12000
#define SATELLITE_MS 2000

typedef struct {
  Window window;
  int64_t next_ms;
} MotionData;

static GPoint prv_polar(GPoint centre, int32_t angle, int32_t radius) {
  return GPoint(centre.x + (int16_t)(sin_lookup(angle) * radius / TRIG_MAX_RATIO),
                centre.y - (int16_t)(cos_lookup(angle) * radius / TRIG_MAX_RATIO));
}

static void prv_radial_line(GContext *ctx, GPoint centre, int32_t angle, int32_t from, int32_t to,
                            uint8_t width) {
  graphics_context_set_stroke_width(ctx, width);
  graphics_draw_line(ctx, prv_polar(centre, angle, from), prv_polar(centre, angle, to));
}

static void prv_update(Layer *layer, GContext *ctx) {
  const GRect bounds = layer->bounds;
  const int16_t w = bounds.size.w;
  const int16_t h = bounds.size.h;
  const int64_t now_ms = (int64_t)pbl_realtime_ms();
  struct pbl_tm now;
  clock_get_time_tm(&now);
  // The second hand sweeps: the wall clock's second, and how far into it
  const uint32_t minute_ms = (uint32_t)now.tm_sec * 1000U + (uint32_t)(now_ms % 1000);

  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &bounds);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_context_set_stroke_color(ctx, GColorBlack);

  // The dial: a tick a minute, heavier on the hours and heaviest on the quarters
  const GPoint centre = GPoint(w / 2, (int16_t)(h * 2 / 5));
  const int16_t radius = (int16_t)(w * 3 / 8);
  for (int tick = 0; tick < 60; tick++) {
    const int32_t angle = TRIG_MAX_ANGLE * tick / 60;
    if (tick % 15 == 0) {
      prv_radial_line(ctx, centre, angle, radius - 30, radius, 7);
    } else if (tick % 5 == 0) {
      prv_radial_line(ctx, centre, angle, radius - 20, radius, 5);
    } else {
      prv_radial_line(ctx, centre, angle, radius - 7, radius, 1);
    }
  }

  // The moon's track, the moon on it and a satellite around the moon
  const int16_t track = radius + 26;
  graphics_context_set_stroke_width(ctx, 1);
  graphics_draw_circle(ctx, centre, (uint16_t)track);
  const int32_t moon_angle =
      TRIG_MAX_ANGLE - (int32_t)((uint64_t)(now_ms % MOON_MS) * TRIG_MAX_ANGLE / MOON_MS);
  const GPoint moon = prv_polar(centre, moon_angle, track);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_circle(ctx, moon, 15);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_circle(ctx, moon, 11);
  const int32_t satellite_angle =
      (int32_t)((uint64_t)(now_ms % SATELLITE_MS) * TRIG_MAX_ANGLE / SATELLITE_MS);
  graphics_fill_circle(ctx, prv_polar(moon, satellite_angle, 24), 4);

  // The hands
  const int32_t minute_angle =
      (int32_t)(((uint64_t)now.tm_min * 60000U + minute_ms) * TRIG_MAX_ANGLE / 3600000U);
  const int32_t hour_angle = (int32_t)(((uint64_t)(now.tm_hour % 12) * 3600U +
                                        (uint64_t)now.tm_min * 60U + (uint64_t)now.tm_sec) *
                                       TRIG_MAX_ANGLE / 43200U);
  const int32_t second_angle = (int32_t)((uint64_t)minute_ms * TRIG_MAX_ANGLE / 60000U);
  prv_radial_line(ctx, centre, hour_angle, -18, radius * 11 / 20, 11);
  prv_radial_line(ctx, centre, minute_angle, -18, radius * 17 / 20, 7);
  // The second hand: a counterweight, and a ring it carries near its tip
  prv_radial_line(ctx, centre, second_angle, -44, radius - 58, 3);
  prv_radial_line(ctx, centre, second_angle, radius - 34, radius - 12, 3);
  graphics_context_set_stroke_width(ctx, 3);
  graphics_draw_circle(ctx, prv_polar(centre, second_angle, radius - 46), 12);
  graphics_fill_circle(ctx, prv_polar(centre, second_angle, -44), 7);
  graphics_fill_circle(ctx, centre, 10);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_circle(ctx, centre, 3);
  graphics_context_set_fill_color(ctx, GColorBlack);

  // The hours of the day: those gone by are filled
  const int16_t margin = w / 10;
  const int16_t span = w - 2 * margin;
  const int16_t hours_y = (int16_t)(h * 13 / 16);
  for (int hour = 0; hour < 24; hour++) {
    const GPoint pip = GPoint(margin + (int16_t)(span * (2 * hour + 1) / 48), hours_y);
    if (hour < now.tm_hour) {
      graphics_fill_circle(ctx, pip, 4);
    } else if (hour == now.tm_hour) {
      graphics_fill_circle(ctx, pip, 7);
    } else {
      graphics_context_set_stroke_width(ctx, 1);
      graphics_draw_circle(ctx, pip, 4);
    }
  }

  // The minute: a bar that fills as it passes
  const GRect bar = GRect(margin, hours_y + 34, span, 18);
  graphics_context_set_stroke_width(ctx, 1);
  graphics_draw_round_rect(ctx, &bar, 9);
  const int16_t filled = (int16_t)((uint32_t)(span - 8) * minute_ms / 60000U);
  if (filled >= 10) {
    graphics_fill_round_rect(ctx, &GRect(bar.origin.x + 4, bar.origin.y + 4, filled, 10), 5,
                             GCornersAll);
  }
}

static void prv_frame(void *unused) {
  MotionData *data = app_state_get_user_data();
  layer_mark_dirty(&data->window.layer);

  // Frames keep to their schedule whatever drawing one takes; a late one does not push the rest
  const int64_t now = (int64_t)pbl_realtime_ms();
  data->next_ms += FRAME_MS;
  if (data->next_ms <= now) {
    data->next_ms = now + FRAME_MS / 2;
  }
  app_timer_register((uint32_t)(data->next_ms - now), prv_frame, nullptr);
}

static void prv_main(void) {
  MotionData *data = app_zalloc_check(sizeof(MotionData));
  app_state_set_user_data(data);
  data->next_ms = (int64_t)pbl_realtime_ms() + FRAME_MS;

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
          .whole_display = true,
        },
    .name = "Motion",
  };
  return (const PebbleProcessMd *)&s_app_md;
}
