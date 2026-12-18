/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <pbl/kernel/time.h>
#include <pbl/services/clock.h>
#include <pbl/services/time.h>
#ifdef CONFIG_READER_GREY
#include <pbl/services/compositor/compositor_private.h>
#endif
#include "animated_face.h"

#include <pbl/util/math.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/battery_state_service.h>
#include <applib/fonts/fonts.h>
#include <applib/graphics/framebuffer.h>
#include <applib/graphics/graphics.h>
#include <applib/graphics/graphics_private.h>
#include <applib/graphics/gtypes.h>
#include <applib/graphics/text.h>
#include <applib/ui/app_window_stack.h>
#include <applib/ui/window.h>
#include <process_management/pebble_process_md.h>
#include <process_state/app_state/app_state.h>

#define FRAME_MS 20

typedef struct {
  AnimatedFace face;
  GFont time_font;
  GFont pill_font;
  uint64_t start_ms;
  uint64_t last_ms;
  int32_t x_q8;
  int32_t y_q8;
  int32_t vx_q8;
  int32_t vy_q8;
  int bounces;
  bool inited;
} DvdData;

static const char *const s_mon[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                      "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

static uint32_t prv_isqrt(uint32_t v) {
  uint32_t res = 0U;
  uint32_t bit = 1U << 30;
  while (bit > v) {
    bit >>= 2;
  }
  while (bit != 0U) {
    if (v >= res + bit) {
      v -= res + bit;
      res = (res >> 1) + bit;
    } else {
      res >>= 1;
    }
    bit >>= 2;
  }
  return res;
}

static void prv_fb_hline(GBitmap *fb, GBitmapFormat fmt, int y, int x0, int x1, bool white) {
  const GBitmapDataRowInfo ri = gbitmap_get_data_row_info(fb, (uint16_t)y);
  if (x0 < (int)ri.min_x) {
    x0 = (int)ri.min_x;
  }
  if (x1 > (int)ri.max_x) {
    x1 = (int)ri.max_x;
  }
  if (x0 > x1) {
    return;
  }
  if (fmt == GBitmapFormat1Bit) {
    const int b0 = x0 >> 3;
    const int b1 = x1 >> 3;
    const uint8_t m0 = (uint8_t)(0xFFU << (x0 & 7));
    const uint8_t m1 = (uint8_t)(0xFFU >> (7 - (x1 & 7)));
    if (b0 == b1) {
      const uint8_t m = m0 & m1;
      if (white) {
        ri.data[b0] |= m;
      } else {
        ri.data[b0] &= (uint8_t)~m;
      }
      return;
    }
    if (white) {
      ri.data[b0] |= m0;
    } else {
      ri.data[b0] &= (uint8_t)~m0;
    }
    if (b1 > b0 + 1) {
      memset(&ri.data[b0 + 1], white ? 0xFF : 0x00, (size_t)(b1 - b0 - 1));
    }
    if (white) {
      ri.data[b1] |= m1;
    } else {
      ri.data[b1] &= (uint8_t)~m1;
    }
  } else {
    memset(&ri.data[x0], white ? GColorWhiteARGB8 : GColorBlackARGB8, (size_t)(x1 - x0 + 1));
  }
}

static void prv_fb_fill_ellipse(GBitmap *fb, GBitmapFormat fmt, int h, int cx, int cy, int rx,
                                int ry, bool white) {
  if (rx <= 0 || ry <= 0) {
    return;
  }
  const int32_t rx2 = (int32_t)rx * rx;
  const int32_t ry2 = (int32_t)ry * ry;
  int y0 = cy - ry;
  int y1 = cy + ry;
  if (y0 < 0) {
    y0 = 0;
  }
  if (y1 >= h) {
    y1 = h - 1;
  }
  for (int y = y0; y <= y1; ++y) {
    const int dy = y - cy;
    const int32_t rem = ry2 - dy * dy;
    if (rem < 0) {
      continue;
    }
    const int dx = (int)prv_isqrt((uint32_t)(((int64_t)rx2 * rem) / ry2));
    prv_fb_hline(fb, fmt, y, cx - dx, cx + dx, white);
  }
}

static void prv_update(Layer *layer, GContext *ctx) {
  static const uint8_t bayer4[16] = {
    0U, 8U, 2U, 10U, 12U, 4U, 14U, 6U, 3U, 11U, 1U, 9U, 15U, 7U, 13U, 5U,
  };
  static const uint8_t dither_levels[5] = {16U, 13U, 15U, 11U, 16U};

  DvdData *ds = app_state_get_user_data();
  const GRect bounds = layer->bounds;
  const int16_t w = bounds.size.w;
  const int16_t h = bounds.size.h;
  const int factor = w >= 400 ? 2 : 1;
  const int logo_w = PBL_MIN(116 * factor, (int)(w * 48 / 100));
  const int disc_h = 24 * factor;
  const int logo_h = 60 * factor;
  const int min_y = (h >= 300) ? 32 : 14;
  const int max_x = PBL_MAX(0, (int)w - logo_w);
  const int max_y = PBL_MAX(min_y, (int)h - logo_h);

  const uint64_t up_ms = pbl_uptime_ms();
  if (!ds->inited) {
    ds->x_q8 = (int32_t)(max_x / 2) << 8;
    ds->y_q8 = (int32_t)((min_y + max_y) / 2) << 8;
    /* 34 px/s horizontal, 28 px/s vertical (= 68 / 56 physical px/s on 2x X4 Pro). */
    ds->vx_q8 = (34 * factor) << 8;
    ds->vy_q8 = (28 * factor) << 8;
    ds->last_ms = up_ms;
    ds->inited = true;
  }

  uint64_t dt_u64 = up_ms - ds->last_ms;
  if (dt_u64 > 100ULL) {
    dt_u64 = 100ULL;
  }
  const int32_t dt_ms = (int32_t)dt_u64;
  ds->last_ms = up_ms;

  ds->x_q8 += (ds->vx_q8 * dt_ms) / 1000;
  ds->y_q8 += (ds->vy_q8 * dt_ms) / 1000;

  if (ds->x_q8 <= 0) {
    ds->x_q8 = 0;
    ds->vx_q8 = ds->vx_q8 < 0 ? -ds->vx_q8 : ds->vx_q8;
    ds->bounces++;
  } else if (ds->x_q8 >= (max_x << 8)) {
    ds->x_q8 = max_x << 8;
    ds->vx_q8 = ds->vx_q8 > 0 ? -ds->vx_q8 : ds->vx_q8;
    ds->bounces++;
  }
  if (ds->y_q8 <= (min_y << 8)) {
    ds->y_q8 = min_y << 8;
    ds->vy_q8 = ds->vy_q8 < 0 ? -ds->vy_q8 : ds->vy_q8;
    ds->bounces++;
  } else if (ds->y_q8 >= (max_y << 8)) {
    ds->y_q8 = max_y << 8;
    ds->vy_q8 = ds->vy_q8 > 0 ? -ds->vy_q8 : ds->vy_q8;
    ds->bounces++;
  }

  const int lx = (ds->x_q8 + 128) >> 8;
  const int ly = (ds->y_q8 + 128) >> 8;

  struct pbl_tm now;
  clock_get_time_tm(&now);

  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &bounds);
  graphics_context_set_text_color(ctx, GColorWhite);

  /* Bold HH:MM perched directly above the elliptical DVD disc. */
  char tbuf[8];
  pbl_strftime_r(tbuf, sizeof(tbuf), clock_is_24h_style() ? "%R" : "%l:%M", &now);
  const GRect tbox = GRect(lx - 4, ly - 4, logo_w + 8, 38 * factor);
  graphics_draw_text(ctx, tbuf, ds->time_font, tbox, GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);

  const int disc_cx = lx + logo_w / 2;
  const int disc_cy = ly + logo_h - disc_h / 2;
  const int mode = (int)(((up_ms - ds->start_ms) / 3000ULL) % 3ULL);
  const int pill_rx = factor * ((mode == 0) ? 18 : 34);
  const uint8_t thresh = dither_levels[ds->bounces % 5];

  /* Draw native-res disc, fine 1x1 physical Bayer dither, and solid center pill without downscale.
   */
  GBitmap *cap = graphics_capture_frame_buffer(ctx);
  if (cap != nullptr) {
    GBitmap stored;
    GBitmap *fb = cap;
    if (gbitmap_is_scaled2(cap)) {
      stored = gbitmap_scaled2_get_stored(cap);
      fb = &stored;
    }
    const GRect fb_b = gbitmap_get_bounds(fb);
    const GBitmapFormat fmt = gbitmap_get_format(fb);
    const int scale = PBL_MAX(1, (int)fb_b.size.w / PBL_MAX(1, (int)w));

    prv_fb_fill_ellipse(fb, fmt, (int)fb_b.size.h, disc_cx * scale, disc_cy * scale,
                        (logo_w * scale) / 2, (disc_h * scale) / 2, true);

    if (thresh < 16U) {
      const int px0 = PBL_MAX(0, (lx - 4) * scale);
      const int px1 = PBL_MIN((int)fb_b.size.w, (lx + logo_w + 4) * scale);
      const int py0 = PBL_MAX(0, (ly - 4) * scale);
      const int py1 = PBL_MIN((int)fb_b.size.h, (ly + logo_h) * scale);
      for (int py = py0; py < py1; ++py) {
        const GBitmapDataRowInfo ri = gbitmap_get_data_row_info(fb, (uint16_t)py);
        const int x0 = PBL_MAX(px0, (int)ri.min_x);
        const int x1 = PBL_MIN(px1, (int)ri.max_x + 1);
        if (x0 >= x1) {
          continue;
        }
        const unsigned brow = (unsigned)(py & 3) << 2;
        if (fmt == GBitmapFormat1Bit) {
          uint8_t keep = 0xFFU;
          for (unsigned bit = 0U; bit < 8U; ++bit) {
            if (bayer4[brow | (bit & 3U)] >= thresh) {
              keep &= (uint8_t)~(1U << bit);
            }
          }
          int x = x0;
          while (x < x1 && (x & 7) != 0) {
            if (bayer4[brow | ((unsigned)x & 3U)] >= thresh) {
              ri.data[x >> 3] &= (uint8_t)~(1U << (x & 7));
            }
            ++x;
          }
          while (x + 8 <= x1) {
            ri.data[x >> 3] &= keep;
            x += 8;
          }
          for (; x < x1; ++x) {
            if (bayer4[brow | ((unsigned)x & 3U)] >= thresh) {
              ri.data[x >> 3] &= (uint8_t)~(1U << (x & 7));
            }
          }
        } else {
          for (int x = x0; x < x1; ++x) {
            if (bayer4[brow | ((unsigned)x & 3U)] >= thresh) {
              ri.data[x] = GColorBlackARGB8;
            }
          }
        }
      }
    }

    prv_fb_fill_ellipse(fb, fmt, (int)fb_b.size.h, disc_cx * scale, disc_cy * scale,
                        pill_rx * scale, (disc_h / 2 - 1) * scale, true);
    graphics_release_frame_buffer(ctx, cap);
  }

  /* Solid center pill label inside the disc cycling seconds / date / battery every 3 s. */
  char pbuf[12];
  if (mode == 0) {
    snprintf(pbuf, sizeof(pbuf), "%02d", now.tm_sec);
  } else if (mode == 1) {
    snprintf(pbuf, sizeof(pbuf), "%s %02d", s_mon[now.tm_mon % 12], now.tm_mday);
  } else {
    const BatteryChargeState bat = battery_state_service_peek();
    snprintf(pbuf, sizeof(pbuf), "%u%%", (unsigned)bat.charge_percent);
  }
  graphics_context_set_text_color(ctx, GColorBlack);
  const GRect pbox = GRect(disc_cx - pill_rx, disc_cy - 10 * factor, pill_rx * 2, 20 * factor);
  graphics_draw_text(ctx, pbuf, ds->pill_font, pbox, GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);
  animated_face_schedule(&ds->face, FRAME_MS);
}

static void prv_main(void) {
  DvdData *data = app_zalloc_check(sizeof(DvdData));
  app_state_set_user_data(data);
  data->start_ms = pbl_uptime_ms();
  data->time_font = fonts_get_system_font(PBL_DISPLAY_WIDTH >= 400 ? FONT_KEY_LECO_60_NUMBERS_AM_PM
                                                                   : FONT_KEY_BITHAM_30_BLACK);
  data->pill_font = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);

  Window *window = &data->face.window;
  window_init(window, WINDOW_NAME("Drifting Digits"));
  window_set_fullscreen(window, true);
  layer_set_update_proc(&window->layer, prv_update);
  app_focus_service_subscribe(animated_face_focus);
  app_window_stack_push(window, false /* animated */);

#ifdef CONFIG_READER_GREY
  // Keep the clock text on the same binary scan as the moving graphics.
  compositor_display_set_app_fast(true);
#endif
  app_event_loop();
#ifdef CONFIG_READER_GREY
  compositor_display_set_app_fast(false);
#endif
}

const PebbleProcessMd *dvd_face_get_app_info(void) {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          // UUID: 3d6b1e4c-9053-4faa-bc36-8e20a145d106
          .uuid =
              {0x3d, 0x6b, 0x1e, 0x4c, 0x90, 0x53, 0x4f, 0xaa, 0xbc, 0x36, 0x8e, 0x20, 0xa1, 0x45,
               0xd1, 0x06},
          .main_func = prv_main,
          .process_type = ProcessTypeWatchface,
          .whole_display = true,
        },
    .name = "Drifting Digits",
  };
  return (const PebbleProcessMd *)&s_app_md;
}
