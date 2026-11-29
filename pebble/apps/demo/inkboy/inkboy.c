/* SPDX-License-Identifier: Apache-2.0 */

#include "gb_emulator.h"

#include <stdio.h>

#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>

#include <applib/app.h>
#include <applib/ui/ui.h>
#include <process_management/pebble_process_md.h>
#include <process_state/app_state/app_state.h>

PBL_LOG_MODULE_DEFINE(inkboy_demo, LOG_LEVEL_INFO);

static const uint8_t s_rom[] = {
#include "inkboy_rom.inc"
};

typedef struct {
  Window window;
  Layer game_layer;
  Layer status_layer;
  AppTimer *timer;
  GBitmap *image;
  uint32_t frames;
  uint32_t recent_frames;
  uint32_t recent_draws;
  uint64_t interval_start;
  uint64_t next_frame_us;
  char status[40];
  bool running;
} InkBoy;

static void prv_draw_background(Layer *layer, GContext *ctx) {
  const int16_t x = (layer->bounds.size.w - GB_WIDTH) / 2;
  const int16_t y = (layer->bounds.size.h - GB_HEIGHT) / 2;
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &layer->bounds);
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_context_set_compositing_mode(ctx, GCompOpAssign);
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD);
  graphics_draw_text(ctx, "InkBoy display demo", font, GRect(0, y - 49, layer->bounds.size.w, 28),
                     GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  graphics_context_set_stroke_color(ctx, GColorBlack);
  graphics_draw_rect(ctx, &GRect(x - 1, y - 1, GB_WIDTH + 2, GB_HEIGHT + 2));
  // Compare a stationary patch inside the scanned rows with one above them.
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &GRect(x - 28, y + 40, 16, 16));
  graphics_fill_rect(ctx, &GRect(x - 28, y - 24, 16, 16));
}

static void prv_draw_game(Layer *layer, GContext *ctx) {
  InkBoy *demo = app_state_get_user_data();
  if (demo->image) {
    graphics_context_set_compositing_mode(ctx, GCompOpAssign);
    graphics_draw_bitmap_in_rect(ctx, demo->image, &layer->bounds);
  }
  demo->recent_draws++;
}

static void prv_draw_status(Layer *layer, GContext *ctx) {
  InkBoy *demo = app_state_get_user_data();
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &layer->bounds);
  graphics_context_set_text_color(ctx, GColorBlack);
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  graphics_draw_text(ctx, demo->status, font, layer->bounds, GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, NULL);
}

static void prv_render(InkBoy *demo) {
  // The same screen-fixed 4x4 dither and shade thresholds used by InkBoy.
  static const uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  static const uint8_t thresholds[] = {0, 5, 11, 16};
  static uint8_t dither[4][256];
  static bool ready;
  if (!ready) {
    for (unsigned y = 0; y < 4; ++y) {
      for (unsigned byte = 0; byte < 256; ++byte) {
        for (unsigned bit = 0; bit < 4; ++bit) {
          const unsigned shade = (byte >> (2 * bit)) & 3;
          if (bayer[y][bit] >= thresholds[shade]) {
            dither[y][byte] |= 1U << bit;
          }
        }
      }
    }
    ready = true;
  }
  const uint8_t *pixels = gb_emulator_pixels();
  for (unsigned y = 0; y < GB_HEIGHT; y++) {
    const uint8_t *source = pixels + y * GB_PACKED_ROW;
    const uint8_t *map = dither[y % 4];
    GBitmapDataRowInfo row = gbitmap_get_data_row_info(demo->image, y);
    for (unsigned i = 0; i < GB_WIDTH / 8; i++) {
      row.data[i] = map[source[2 * i]] | (map[source[2 * i + 1]] << 4);
    }
  }
}

static void prv_tick(void *context) {
  InkBoy *demo = context;
  demo->timer = NULL;
  const uint64_t wake_us = pbl_uptime_ms() * 1000;
  const uint64_t overdue = wake_us > demo->next_frame_us ? wake_us - demo->next_frame_us : 0;
  enum {
    FRAME_US = 16743,
    MAX_BATCH = 3
  };
  unsigned steps = 1 + overdue / FRAME_US;
  if (steps > MAX_BATCH) {
    steps = MAX_BATCH;
    demo->next_frame_us = wake_us - (steps - 1) * FRAME_US;
  }
  bool publish = ((demo->frames + steps) / 2) != (demo->frames / 2);
  for (unsigned step = 0; step < steps; ++step) {
    if (!gb_emulator_frame(!publish || step + 1 < steps)) {
      snprintf(demo->status, sizeof(demo->status), "Core error %d", gb_emulator_error());
      layer_mark_dirty(&demo->status_layer);
      return;
    }
  }
  demo->frames += steps;
  demo->recent_frames += steps;
  if (publish) {
    prv_render(demo);
    layer_mark_dirty(&demo->game_layer);
  }
  uint64_t now = pbl_uptime_ms();
  const uint64_t elapsed = now - demo->interval_start;
  if (elapsed >= 1000) {
    const unsigned game = demo->recent_frames * 1000U / elapsed;
    const unsigned draw = demo->recent_draws * 1000U / elapsed;
    snprintf(demo->status, sizeof(demo->status), "Game %u FPS  |  Draw %u FPS", game, draw);
    layer_mark_dirty(&demo->status_layer);
    PBL_LOG_INFO("Game %u FPS draw %u FPS ROM vblank %u", game, draw,
                 (unsigned)gb_emulator_demo_counter());
    demo->recent_frames = 0;
    demo->recent_draws = 0;
    demo->interval_start = now;
  }

  demo->next_frame_us += steps * FRAME_US;
  const uint64_t now_us = now * 1000;
  const uint64_t delay_us = demo->next_frame_us > now_us ? demo->next_frame_us - now_us : 1000;
  demo->timer = app_timer_register((delay_us + 999) / 1000, prv_tick, demo);
}

static void prv_main(void) {
  InkBoy demo = {0};
  app_state_set_user_data(&demo);
  demo.image = gbitmap_create_blank(GSize(GB_WIDTH, GB_HEIGHT), GBitmapFormat1Bit);
  demo.running = demo.image && gb_emulator_init(s_rom, sizeof(s_rom));
  demo.interval_start = pbl_uptime_ms();
  demo.next_frame_us = demo.interval_start * 1000;
  snprintf(demo.status, sizeof(demo.status), "%s", demo.running ? "Starting" : "Unable to start");
  if (!demo.running) {
    PBL_LOG_ERR("InkBoy init failed: image=%d core=%d", demo.image != NULL, gb_emulator_error());
  }
  window_init(&demo.window, WINDOW_NAME("InkBoy Display"));
  window_set_fullscreen(&demo.window, true);
  Layer *root = window_get_root_layer(&demo.window);
  const GSize size = root->bounds.size;
  const int16_t x = (size.w - GB_WIDTH) / 2;
  const int16_t y = (size.h - GB_HEIGHT) / 2;
  layer_set_update_proc(root, prv_draw_background);
  layer_init(&demo.game_layer, &GRect(x, y, GB_WIDTH, GB_HEIGHT));
  layer_set_update_proc(&demo.game_layer, prv_draw_game);
  layer_add_child(root, &demo.game_layer);
  layer_init(&demo.status_layer, &GRect(0, y + GB_HEIGHT + 12, size.w, 24));
  layer_set_update_proc(&demo.status_layer, prv_draw_status);
  layer_add_child(root, &demo.status_layer);
  app_window_stack_push(&demo.window, false);
  if (demo.running) {
    demo.timer = app_timer_register(1, prv_tick, &demo);
  }
  app_event_loop();
  if (demo.timer) {
    app_timer_cancel(demo.timer);
  }
  gb_emulator_shutdown();
  if (demo.image) {
    gbitmap_destroy(demo.image);
  }
}

const PebbleProcessMd *inkboy_demo_get_app_info(void) {
  static const PebbleProcessMdSystem info = {
    .common.main_func = prv_main,
    .name = "InkBoy Display",
  };
  return (const PebbleProcessMd *)&info;
}
