/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "animated_face.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <pbl/kernel/time.h>
#include <pbl/services/clock.h>
#include <pbl/util/math.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/graphics_private.h>
#include <applib/graphics/gtypes.h>
#include <applib/ui/app_window_stack.h>
#include <applib/ui/window.h>
#include <process_management/pebble_process_md.h>
#include <process_state/app_state/app_state.h>

#define FRAME_MS      25
#define CYCLE_MS      2950U
#define CASCADE_MS    2700U
#define MAX_FALL_COLS 120

typedef struct {
  AnimatedFace face;
  uint64_t start_ms;
  bool inited;
  uint32_t cycle_idx;
  bool old_grid[12][10];
  bool new_grid[12][10];
  uint16_t clear_speed[MAX_FALL_COLS];
  uint16_t new_speed[MAX_FALL_COLS];
  uint32_t rng;
} WaterfallData;

static uint32_t prv_xorshift(uint32_t *s) {
  uint32_t x = *s ? *s : 0x12345678U;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  *s = x;
  return x;
}

static void prv_fill_grid(bool grid[12][10]) {
  static const uint16_t k_digits[10] = {
    0x7B6FU, /* 0 */
    0x3249U, /* 1 */
    0x73E7U, /* 2 */
    0x73CFU, /* 3 */
    0x5BC9U, /* 4 */
    0x79CFU, /* 5 */
    0x79EFU, /* 6 */
    0x7249U, /* 7 */
    0x7BEFU, /* 8 */
    0x7BCFU, /* 9 */
  };
  struct pbl_tm now;
  clock_get_time_tm(&now);
  const unsigned hr = clock_is_24h_style() ? (unsigned)now.tm_hour : (now.tm_hour + 11U) % 12U + 1U;
  const unsigned mn = (unsigned)now.tm_min % 60U;
  const unsigned sc = (unsigned)now.tm_sec % 60U;
  const uint8_t d[8] = {
    (uint8_t)(hr / 10U), (uint8_t)(hr % 10U), (uint8_t)(mn / 10U), (uint8_t)(mn % 10U),
    (uint8_t)(mn / 10U), (uint8_t)(mn % 10U), (uint8_t)(sc / 10U), (uint8_t)(sc % 10U),
  };
  for (int gc = 0; gc < 12; ++gc) {
    for (int gr = 0; gr < 10; ++gr) {
      const int slot = (gr / 5) * 4 + (gc / 3);
      const int dc = gc % 3;
      const int dr = gr % 5;
      grid[gc][gr] = ((k_digits[d[slot]] >> (14 - dr * 3 - dc)) & 1U) != 0U;
    }
  }
}

#ifdef CONFIG_READER_GREY
// Each four-pixel stream occupies half a byte. Write in display row order so
// advancing all 120 streams takes a single sequential pass through PSRAM.
static bool prv_render_streams(GContext *ctx, WaterfallData *ws, uint32_t clear_base,
                               uint32_t new_base) {
  GBitmap *fb = graphics_capture_frame_buffer(ctx);
  if (!fb) {
    return false;
  }
  const GRect bounds = gbitmap_get_bounds(fb);
  if (gbitmap_get_format(fb) != GBitmapFormat1Bit || bounds.size.w != 480 || bounds.size.h != 800) {
    graphics_release_frame_buffer(ctx, fb);
    return false;
  }
  // Between a grid boundary and the next moving front, every row is identical.
  uint8_t boundaries[800 / 8] = {};
  uint8_t pattern[60];
  uint16_t clear[MAX_FALL_COLS], pour[MAX_FALL_COLS];
  for (int i = 0; i < MAX_FALL_COLS; i++) {
    clear[i] = (clear_base * ws->clear_speed[i] * 800U) >> 16;
    pour[i] = PBL_MIN(clear[i], (new_base * ws->new_speed[i] * 800U) >> 16);
    if (clear[i] < 800) {
      boundaries[clear[i] / 8] |= 1U << (clear[i] % 8);
    }
    if (pour[i] < 800) {
      boundaries[pour[i] / 8] |= 1U << (pour[i] % 8);
    }
  }
  for (int y = 0; y < 800; y++) {
    uint8_t *row = gbitmap_get_data_row_info(fb, y).data;
    if (y >= 398 && y < 402) {
      memset(row, 0, 60);
      continue;
    }
    if (y % 80 && y != 402 && !(boundaries[y / 8] & (1U << (y % 8)))) {
      memcpy(row, pattern, sizeof(pattern));
      continue;
    }
    const int gr = y / 80;
    for (int gc = 0; gc < 12; gc++) {
      uint8_t old = ws->old_grid[gc][gr] ? 0xff : 0;
      uint8_t next = ws->new_grid[gc][gr] ? 0xff : 0;
      for (int k = 0; k < 5; k++) {
        int i = gc * 10 + k * 2;
        uint8_t lo = y < pour[i] ? next : (y >= clear[i] ? old : 0);
        uint8_t hi = y < pour[i + 1] ? next : (y >= clear[i + 1] ? old : 0);
        pattern[i / 2] = (lo & 0x0f) | (hi & 0xf0);
      }
      pattern[gc * 5] &= (gc && gc % 3 == 0) ? 0xf0 : 0xfe;
    }
    memcpy(row, pattern, sizeof(pattern));
  }
  graphics_release_frame_buffer(ctx, fb);
  return true;
}
#endif

static void prv_update(Layer *layer, GContext *ctx) {
  WaterfallData *ws = app_state_get_user_data();
  const GRect bounds = layer->bounds;
  const int16_t w = bounds.size.w;
  const int16_t h = bounds.size.h;
  const int cols = PBL_MIN((int)MAX_FALL_COLS, PBL_MAX(24, (int)(w / 2)));
  const int col_w = PBL_MAX(1, (int)(w / cols));
  const uint64_t frame_start = pbl_uptime_ms();
  const uint64_t elapsed = frame_start - ws->start_ms;
  const uint32_t cyc = (uint32_t)(elapsed / CYCLE_MS);

  if (!ws->inited || cyc != ws->cycle_idx) {
    if (!ws->inited) {
      ws->rng = 0xCAFEBABEU;
      memset(ws->old_grid, 0, sizeof(ws->old_grid));
      prv_fill_grid(ws->new_grid);
      ws->inited = true;
    } else {
      memcpy(ws->old_grid, ws->new_grid, sizeof(ws->old_grid));
      prv_fill_grid(ws->new_grid);
    }
    ws->cycle_idx = cyc;
    for (int c = 0; c < MAX_FALL_COLS; ++c) {
      ws->clear_speed[c] = (uint16_t)(256U + (prv_xorshift(&ws->rng) & 0xFFU));
      ws->new_speed[c] = (uint16_t)(256U + (prv_xorshift(&ws->rng) & 0xFFU));
    }
  }

  /* Smoothstep EaseInOut in Q10 (0..1024) over the 2.7 s active cascade window. */
  const uint32_t phase_ms = (uint32_t)(elapsed % CYCLE_MS);
  // Sleep through the still part of the cycle, including the render time.
  const uint32_t interval = phase_ms >= CASCADE_MS ? CYCLE_MS - phase_ms : FRAME_MS;
  const uint32_t u = (phase_ms >= CASCADE_MS) ? 1024U : (phase_ms * 1024U) / CASCADE_MS;
  const uint32_t p = (u * u * (3072U - 2U * u)) >> 20;
  const uint32_t clear_p = PBL_MIN(1024U, p * 2U);
  uint32_t new_p = 0U;
  if (cyc == 0U) {
    new_p = p;
  } else if (p * 4U > 1024U) {
    new_p = PBL_MIN(1024U, (p * 4U - 1024U) / 3U);
  }
  const uint32_t clear_base = clear_p >> 2;
  const uint32_t new_base = new_p >> 2;

#ifdef CONFIG_READER_GREY
  if (w == 480 && h == 800 && prv_render_streams(ctx, ws, clear_base, new_base)) {
    animated_face_schedule_at(&ws->face, frame_start + interval);
    return;
  }
#endif
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &bounds);
  graphics_context_set_fill_color(ctx, GColorWhite);

  const int cell_w = PBL_MAX(1, (int)(w / 12));
  const int digit_w = cell_w * 3;
  const int mid_y = h / 2;

  for (int col = 0; col < cols; ++col) {
    const int x0 = col * col_w;
    const int gc = PBL_MIN(11, x0 / cell_w);
    const bool is_digit_gap = (x0 > 0 && (x0 % digit_w) == 0);
    const bool is_grid_line = ((x0 % cell_w) == 0);
    if (is_digit_gap) {
      continue;
    }
    const int draw_x = is_grid_line ? (x0 + 1) : x0;
    const int draw_w = is_grid_line ? (col_w - 1) : col_w;
    if (draw_w <= 0) {
      continue;
    }

    int cfy = (int)(((uint64_t)clear_base * ws->clear_speed[col] * (uint32_t)h) >> 16);
    int nfy = (int)(((uint64_t)new_base * ws->new_speed[col] * (uint32_t)h) >> 16);
    if (cfy > h) {
      cfy = h;
    }
    if (nfy > cfy) {
      nfy = cfy;
    }

    int span_y0 = -1;
    int span_y1 = -1;
    for (int gr = 0; gr < 10; ++gr) {
      int ry0 = (gr * h) / 10;
      int ry1 = ((gr + 1) * h) / 10 - 1;
      if (gr == 4) {
        ry1 = mid_y - 3;
      } else if (gr == 5) {
        ry0 = mid_y + 2;
      }
      if (ws->new_grid[gc][gr]) {
        const int s1 = PBL_MIN(nfy - 1, ry1);
        if (s1 >= ry0) {
          if (span_y0 >= 0 && ry0 <= span_y1 + 1) {
            if (s1 > span_y1) {
              span_y1 = s1;
            }
          } else {
            if (span_y0 >= 0) {
              graphics_fill_rect(ctx, &GRect(draw_x, span_y0, draw_w, span_y1 - span_y0 + 1));
            }
            span_y0 = ry0;
            span_y1 = s1;
          }
        }
      }
      if (ws->old_grid[gc][gr]) {
        const int o0 = PBL_MAX(cfy, ry0);
        if (ry1 >= o0) {
          if (span_y0 >= 0 && o0 <= span_y1 + 1) {
            if (ry1 > span_y1) {
              span_y1 = ry1;
            }
          } else {
            if (span_y0 >= 0) {
              graphics_fill_rect(ctx, &GRect(draw_x, span_y0, draw_w, span_y1 - span_y0 + 1));
            }
            span_y0 = o0;
            span_y1 = ry1;
          }
        }
      }
    }
    if (span_y0 >= 0) {
      graphics_fill_rect(ctx, &GRect(draw_x, span_y0, draw_w, span_y1 - span_y0 + 1));
    }
  }
  animated_face_schedule_at(&ws->face, frame_start + interval);
}

static void prv_main(void) {
  WaterfallData *data = app_zalloc_check(sizeof(WaterfallData));
  app_state_set_user_data(data);
  data->start_ms = pbl_uptime_ms();

  Window *window = &data->face.window;
  window_init(window, WINDOW_NAME("Waterfall"));
  window_set_fullscreen(window, true);
  layer_set_update_proc(&window->layer, prv_update);
  app_focus_service_subscribe(animated_face_focus);
  app_window_stack_push(window, false /* animated */);

  app_event_loop();
}

const PebbleProcessMd *waterfall_face_get_app_info(void) {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          // UUID: 2c5a0d3b-8f42-4e99-ab25-7d1f9034c105
          .uuid =
              {0x2c, 0x5a, 0x0d, 0x3b, 0x8f, 0x42, 0x4e, 0x99, 0xab, 0x25, 0x7d, 0x1f, 0x90, 0x34,
               0xc1, 0x05},
          .main_func = prv_main,
          .process_type = ProcessTypeWatchface,
          .whole_display = true,
        },
    .name = "Waterfall",
  };
  return (const PebbleProcessMd *)&s_app_md;
}
