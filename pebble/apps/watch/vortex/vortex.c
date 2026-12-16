/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <pbl/kernel/time.h>
#include <pbl/services/clock.h>
#ifdef CONFIG_READER_GREY
#include <pbl/services/compositor/compositor_private.h>
#endif
#include <pbl/util/math.h>
#include <pbl/util/trig.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/app_timer.h>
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

#define FRAME_MS 25
#define CYCLE_MS 4400

typedef struct {
  Window window;
  GFont time_font;
  GFont date_font;
  AppTimer *timer;
} VortexData;

static const char *const s_wday[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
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

static void prv_fb_fill_circle(GBitmap *fb, GBitmapFormat fmt, int h, int cx, int cy, int r,
                               bool white) {
  if (r <= 0) {
    return;
  }
  const int r2 = r * r;
  int y0 = cy - r;
  int y1 = cy + r;
  if (y0 < 0) {
    y0 = 0;
  }
  if (y1 >= h) {
    y1 = h - 1;
  }
  for (int y = y0; y <= y1; ++y) {
    const int dy = y - cy;
    const int dx = (int)prv_isqrt((uint32_t)(r2 - dy * dy));
    prv_fb_hline(fb, fmt, y, cx - dx, cx + dx, white);
  }
}

static void prv_fb_draw_ring(GBitmap *fb, GBitmapFormat fmt, int h, int cx, int cy, int r_out,
                             int r_in, bool white) {
  const int ro2 = r_out * r_out;
  const int ri2 = r_in * r_in;
  int y0 = cy - r_out;
  int y1 = cy + r_out;
  if (y0 < 0) {
    y0 = 0;
  }
  if (y1 >= h) {
    y1 = h - 1;
  }
  for (int y = y0; y <= y1; ++y) {
    const int dy = y - cy;
    const int dy2 = dy * dy;
    const int dx_o = (int)prv_isqrt((uint32_t)(ro2 - dy2));
    if (dy2 < ri2) {
      const int dx_i = (int)prv_isqrt((uint32_t)(ri2 - dy2));
      prv_fb_hline(fb, fmt, y, cx - dx_o, cx - dx_i, white);
      prv_fb_hline(fb, fmt, y, cx + dx_i, cx + dx_o, white);
    } else {
      prv_fb_hline(fb, fmt, y, cx - dx_o, cx + dx_o, white);
    }
  }
}

static void prv_frame(void *unused) {
  (void)unused;
  VortexData *data = app_state_get_user_data();
  data->timer = nullptr;
  layer_mark_dirty(&data->window.layer);
}

static void prv_schedule_next(VortexData *data) {
  if (data->timer != nullptr) {
    app_timer_cancel(data->timer);
  }
  data->timer = app_timer_register(FRAME_MS, prv_frame, nullptr);
}

static void prv_update(Layer *layer, GContext *ctx) {
  VortexData *data = app_state_get_user_data();
  const GRect bounds = layer->bounds;
  const int16_t w = bounds.size.w;
  const int16_t h = bounds.size.h;
  const int16_t min_dim = PBL_MIN(w, h);
  const GPoint centre = GPoint(w / 2, h / 2 + (h > w ? 6 : 0));
  const int16_t shield_r_log = (int16_t)((min_dim * 7 / 20) * 66 / 100);

  const uint64_t up_ms = pbl_uptime_ms();
  struct pbl_tm now;
  clock_get_time_tm(&now);
  const uint32_t minute_ms = (uint32_t)now.tm_sec * 1000U + (uint32_t)(pbl_realtime_ms() % 1000U);

  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &bounds);

  /* Render spiral, ring, shield, and spheres directly on the framebuffer at native resolution. */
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
    const int fw = fb_b.size.w;
    const int fh = fb_b.size.h;
    const int scale = PBL_MAX(1, fw / PBL_MAX(1, (int)w));
    const int fmin = PBL_MIN(fw, fh);
    const int cx = fw / 2;
    const int cy = fh / 2 + (fh > fw ? 6 * scale : 0);
    const int ring_r = (fmin * 7) / 20;
    const int inner_r = (ring_r * 21) / 100;
    const int shield_r = (ring_r * 66) / 100;

    const int32_t cyc_ang = (int32_t)(((up_ms % CYCLE_MS) * TRIG_MAX_ANGLE) / CYCLE_MS);
    const int32_t swirl = (TRIG_MAX_RATIO - cos_lookup(cyc_ang)) / 2;
    /* 1.55 rad/s = 16167 TRIG_MAX_ANGLE units per second. */
    const int32_t rot = (int32_t)(((up_ms * 16167ULL) / 1000ULL) % TRIG_MAX_ANGLE);
    const int32_t twist = (int32_t)((95 * TRIG_MAX_ANGLE / 63) -
                                    ((int64_t)swirl * (30 * TRIG_MAX_ANGLE / 63)) / TRIG_MAX_RATIO);
    const int32_t reach = inner_r + (int32_t)((int64_t)(ring_r - inner_r) *
                                              (320 + (swirl * 680) / TRIG_MAX_RATIO) / 1000);

    const int steps = 112;
    for (int arm = 0; arm < 2; ++arm) {
      const int32_t arm_off = arm * (TRIG_MAX_ANGLE / 2);
      const int r0 = (arm == 0) ? (3 * scale) : ((5 * scale) / 2);
      const int r1 = (arm == 0) ? ((7 * scale) / 2) : ((5 * scale) / 2);
      for (int i = 0; i < steps; ++i) {
        int32_t r = (reach * i) / (steps - 1);
        if (i > (steps * 78) / 100) {
          const int num = i - (steps * 78) / 100;
          const int den = (steps - 1) - (steps * 78) / 100;
          r = r + ((ring_r - r) * num) / den;
        }
        const int rad = r0 + (i * r1) / (steps - 1);
        if (r + rad <= shield_r) {
          continue;
        }
        const int32_t ang = rot + arm_off + (int32_t)(((int64_t)twist * i) / (steps - 1));
        const int px = cx + (int)(sin_lookup(ang) * r / TRIG_MAX_RATIO);
        const int py = cy - (int)(cos_lookup(ang) * r / TRIG_MAX_RATIO);
        prv_fb_fill_circle(fb, fmt, fh, px, py, rad, true);
      }
    }

    const int ring_w = PBL_MAX(2, 3 * scale);
    prv_fb_draw_ring(fb, fmt, fh, cx, cy, ring_r + ring_w / 2, ring_r - ring_w / 2, true);
    prv_fb_fill_circle(fb, fmt, fh, cx, cy, shield_r, false);

    const int32_t hr_ang = (int32_t)(((uint64_t)(now.tm_hour % 12) * 3600U +
                                      (uint64_t)now.tm_min * 60U + (uint64_t)now.tm_sec) *
                                     TRIG_MAX_ANGLE / 43200U);
    const int32_t mn_ang =
        (int32_t)(((uint64_t)now.tm_min * 60000U + minute_ms) * TRIG_MAX_ANGLE / 3600000U);
    const int32_t sc_ang = (int32_t)((uint64_t)minute_ms * TRIG_MAX_ANGLE / 60000U);

    const int hx = cx + (int)(sin_lookup(hr_ang) * ring_r / TRIG_MAX_RATIO);
    const int hy = cy - (int)(cos_lookup(hr_ang) * ring_r / TRIG_MAX_RATIO);
    prv_fb_fill_circle(fb, fmt, fh, hx, hy, 14 * scale, true);
    prv_fb_fill_circle(fb, fmt, fh, hx, hy, 5 * scale, false);

    const int mx = cx + (int)(sin_lookup(mn_ang) * ring_r / TRIG_MAX_RATIO);
    const int my = cy - (int)(cos_lookup(mn_ang) * ring_r / TRIG_MAX_RATIO);
    prv_fb_fill_circle(fb, fmt, fh, mx, my, 10 * scale, true);
    prv_fb_fill_circle(fb, fmt, fh, mx, my, 6 * scale, false);

    const int sx = cx + (int)(sin_lookup(sc_ang) * ring_r / TRIG_MAX_RATIO);
    const int sy = cy - (int)(cos_lookup(sc_ang) * ring_r / TRIG_MAX_RATIO);
    prv_fb_fill_circle(fb, fmt, fh, sx, sy, 5 * scale, true);

    graphics_release_frame_buffer(ctx, cap);
  }

  /* Centered bold digital time and date. */
  char tbuf[8];
  snprintf(tbuf, sizeof(tbuf), "%02d:%02d", now.tm_hour, now.tm_min);
  char dbuf[16];
  snprintf(dbuf, sizeof(dbuf), "%s %s %02d", s_wday[now.tm_wday % 7], s_mon[now.tm_mon % 12],
           now.tm_mday);

  graphics_context_set_text_color(ctx, GColorWhite);
  const GRect tbox = GRect(centre.x - shield_r_log, centre.y - 26, shield_r_log * 2, 46);
  graphics_draw_text(ctx, tbuf, data->time_font, tbox, GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);
  const GRect dbox = GRect(centre.x - shield_r_log, centre.y + 18, shield_r_log * 2, 24);
  graphics_draw_text(ctx, dbuf, data->date_font, dbox, GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentCenter, nullptr);

  prv_schedule_next(data);
}

static void prv_main(void) {
  VortexData *data = app_zalloc_check(sizeof(VortexData));
  app_state_set_user_data(data);
  data->time_font = fonts_get_system_font(FONT_KEY_BITHAM_30_BLACK);
  data->date_font = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);

  Window *window = &data->window;
  window_init(window, WINDOW_NAME("Vortex"));
  window_set_fullscreen(window, true);
  layer_set_update_proc(&window->layer, prv_update);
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

const PebbleProcessMd *vortex_face_get_app_info(void) {
  static const PebbleProcessMdSystem s_app_md = {
    .common =
        {
          // UUID: 1b4f9c2a-7e31-4d88-9a14-6c0e8f23b104
          .uuid =
              {0x1b, 0x4f, 0x9c, 0x2a, 0x7e, 0x31, 0x4d, 0x88, 0x9a, 0x14, 0x6c, 0x0e, 0x8f, 0x23,
               0xb1, 0x04},
          .main_func = prv_main,
          .process_type = ProcessTypeWatchface,
          .whole_display = true,
        },
    .name = "Vortex",
  };
  return (const PebbleProcessMd *)&s_app_md;
}
