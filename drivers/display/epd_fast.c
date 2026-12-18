/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "epd_fast.h"

#include <errno.h>
#include <string.h>

#include <pbl/kernel/delay.h>
#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>

PBL_LOG_MODULE_DEFINE(epd_fast, CONFIG_DRIVER_DISPLAY_LOG_LEVEL);

static struct epd_fast *s_active_engine;

/* 5x7 crisp bitmap digits '0'..'9' (bit 4 = leftmost column). */
static const uint8_t s_digit_5x7[10][7] = {
  {0x0EU, 0x11U, 0x13U, 0x15U, 0x19U, 0x11U, 0x0EU}, /* 0 */
  {0x04U, 0x0CU, 0x04U, 0x04U, 0x04U, 0x04U, 0x0EU}, /* 1 */
  {0x0EU, 0x11U, 0x01U, 0x06U, 0x08U, 0x10U, 0x1FU}, /* 2 */
  {0x0EU, 0x11U, 0x01U, 0x06U, 0x01U, 0x11U, 0x0EU}, /* 3 */
  {0x02U, 0x06U, 0x0AU, 0x12U, 0x1FU, 0x02U, 0x02U}, /* 4 */
  {0x1FU, 0x10U, 0x1EU, 0x01U, 0x01U, 0x11U, 0x0EU}, /* 5 */
  {0x06U, 0x08U, 0x10U, 0x1EU, 0x11U, 0x11U, 0x0EU}, /* 6 */
  {0x1FU, 0x01U, 0x02U, 0x04U, 0x08U, 0x08U, 0x08U}, /* 7 */
  {0x0EU, 0x11U, 0x11U, 0x0EU, 0x11U, 0x11U, 0x0EU}, /* 8 */
  {0x0EU, 0x11U, 0x11U, 0x0FU, 0x01U, 0x02U, 0x0CU}, /* 9 */
};

static inline uint16_t prv_align_down(uint16_t v, uint8_t align) {
  return align > 1U ? (uint16_t)(v & ~(uint16_t)(align - 1U)) : v;
}

static inline uint16_t prv_align_up(uint16_t v, uint8_t align, uint16_t max_val) {
  if (align <= 1U) {
    return v > max_val ? max_val : v;
  }
  const uint16_t a = (uint16_t)(v | (uint16_t)(align - 1U));
  return a > max_val ? max_val : a;
}

/* Compute accurate delivered-frame FPS in tenths over the active burst within the last 1000 ms. */
static uint16_t prv_fps_compute(const struct epd_fast *eng, uint64_t now_ms) {
  if (eng->fps_ring_count == 0U) {
    return 0U;
  }
  const uint32_t now32 = (uint32_t)now_ms;
  const uint8_t newest_idx =
      (uint8_t)((eng->fps_ring_head + EPD_FAST_FPS_RING_SIZE - 1U) % EPD_FAST_FPS_RING_SIZE);
  const uint32_t newest = eng->fps_ring_ms[newest_idx];
  if ((uint32_t)(now32 - newest) > 1000U) {
    return 0U;
  }

  /* Walk back across the current active burst (gaps <= 250 ms) within 1000 ms. */
  uint32_t oldest = newest;
  uint32_t prev = newest;
  unsigned count = 1U;
  for (unsigned i = 1U; i < eng->fps_ring_count; ++i) {
    const uint8_t idx =
        (uint8_t)((eng->fps_ring_head + EPD_FAST_FPS_RING_SIZE - 1U - i) % EPD_FAST_FPS_RING_SIZE);
    const uint32_t t = eng->fps_ring_ms[idx];
    if ((uint32_t)(now32 - t) > 1000U) {
      break;
    }
    if ((uint32_t)(prev - t) > 250U && count >= 2U) {
      break;
    }
    oldest = t;
    prev = t;
    count++;
  }
  if (count < 2U) {
    return 10U; /* Single frame in the last second = 1.0 FPS. */
  }
  const uint32_t span = (uint32_t)(newest - oldest);
  if (span == 0U) {
    return 999U;
  }
  const uint64_t tenths = ((uint64_t)(count - 1U) * 10000ULL + span / 2U) / span;
  return (uint16_t)(tenths > 999U ? 999U : tenths);
}

static void prv_fps_record(struct epd_fast *eng, uint64_t now_ms) {
  eng->fps_ring_ms[eng->fps_ring_head] = (uint32_t)now_ms;
  eng->fps_ring_head = (uint8_t)((eng->fps_ring_head + 1U) % EPD_FAST_FPS_RING_SIZE);
  if (eng->fps_ring_count < EPD_FAST_FPS_RING_SIZE) {
    eng->fps_ring_count++;
  }
  eng->stats.delivered_frames++;
  const uint16_t fps = prv_fps_compute(eng, now_ms);
  eng->stats.fps_tenths = fps;
  if (fps > eng->stats.peak_fps_tenths) {
    eng->stats.peak_fps_tenths = fps;
  }
}

/*
 * Stamp a compact "XX.X" FPS badge (white box, 1 px black border, crisp 5x7 black digits) into
 * the top-right corner of the planner target, preserving all surrounding pixels on those rows.
 */
static bool prv_badge_pixel_black(unsigned bx, unsigned by, unsigned bw, unsigned bh,
                                  uint16_t fps_tenths) {
  if (bx == 0U || by == 0U || bx + 1U == bw || by + 1U == bh) {
    return true;
  }
  if (by < 2U || by >= 9U) {
    return false;
  }
  const unsigned gy = by - 2U;
  const unsigned whole = fps_tenths / 10U;
  const unsigned tens = (whole / 10U) % 10U;
  const unsigned ones = whole % 10U;
  const unsigned frac = fps_tenths % 10U;

  /* Layout inside 26x11 box (x = 0..25): border(1)+pad(2) +
   * d0(5)+1+d1(5)+1+dot(2)+1+d2(5)+pad(2)+border(1). */
  if (bx >= 3U && bx < 8U) {
    if (whole < 10U) {
      return false;
    }
    return ((s_digit_5x7[tens][gy] >> (4U - (bx - 3U))) & 1U) != 0U;
  }
  if (bx >= 9U && bx < 14U) {
    return ((s_digit_5x7[ones][gy] >> (4U - (bx - 9U))) & 1U) != 0U;
  }
  if (bx >= 15U && bx < 17U) {
    return gy >= 5U; /* 2x2 decimal point */
  }
  if (bx >= 18U && bx < 23U) {
    return ((s_digit_5x7[frac][gy] >> (4U - (bx - 18U))) & 1U) != 0U;
  }
  return false;
}

struct badge_geom {
  uint16_t ux0;
  uint16_t uy0;
  uint16_t box_w;
  uint16_t box_h;
  unsigned scale;
  bool valid;
};

static struct badge_geom prv_badge_geom(uint16_t w, uint16_t h) {
  const unsigned scale = (w >= 400U) ? 2U : 1U;
  const uint16_t box_w = (uint16_t)(26U * scale);
  const uint16_t box_h = (uint16_t)(11U * scale);
  const uint16_t margin = (uint16_t)(2U * scale);
  if (w < box_w + margin * 2U || h < box_h + margin * 2U) {
    return (struct badge_geom){0};
  }
  return (struct badge_geom){
    .ux0 = (uint16_t)(w - box_w - margin),
    .uy0 = margin,
    .box_w = box_w,
    .box_h = box_h,
    .scale = scale,
    .valid = true,
  };
}

static void prv_badge_overlay_row_1bpp(uint8_t *row_1bpp, uint16_t w, uint16_t h, uint16_t py,
                                       bool rotated, const struct badge_geom *g,
                                       uint16_t fps_tenths) {
  const uint16_t uy = rotated ? (uint16_t)(h - 1U - py) : py;
  if (!g->valid || uy < g->uy0 || uy >= (uint16_t)(g->uy0 + g->box_h)) {
    return;
  }
  const uint16_t dy = (uint16_t)(uy - g->uy0);
  for (uint16_t dx = 0U; dx < g->box_w; ++dx) {
    const uint16_t ux = (uint16_t)(g->ux0 + dx);
    const uint16_t px = rotated ? (uint16_t)(w - 1U - ux) : ux;
    const bool blk = prv_badge_pixel_black(dx / g->scale, dy / g->scale, 26U, 11U, fps_tenths);
    const uint8_t bit = (uint8_t)(0x80U >> (px & 7U));
    if (blk) {
      row_1bpp[px >> 3] &= (uint8_t)~bit;
    } else {
      row_1bpp[px >> 3] |= bit;
    }
  }
}

static void prv_badge_overlay_row_2bpp(uint8_t *row_2bpp, uint16_t w, uint16_t h, uint16_t py,
                                       bool rotated, const struct badge_geom *g,
                                       uint16_t fps_tenths) {
  const uint16_t uy = rotated ? (uint16_t)(h - 1U - py) : py;
  if (!g->valid || uy < g->uy0 || uy >= (uint16_t)(g->uy0 + g->box_h)) {
    return;
  }
  const uint16_t dy = (uint16_t)(uy - g->uy0);
  for (uint16_t dx = 0U; dx < g->box_w; ++dx) {
    const uint16_t ux = (uint16_t)(g->ux0 + dx);
    const uint16_t px = rotated ? (uint16_t)(w - 1U - ux) : ux;
    const bool blk = prv_badge_pixel_black(dx / g->scale, dy / g->scale, 26U, 11U, fps_tenths);
    const uint8_t shade = blk ? 0U : 3U;
    const unsigned shift = (px & 3U) * 2U;
    row_2bpp[px >> 2] = (uint8_t)((row_2bpp[px >> 2] & ~(3U << shift)) | (shade << shift));
  }
}

/* Stamp only badge rows not already covered by [skip_y0 .. skip_y1] in prv_ingest_buffer(). */
static uint32_t prv_stamp_fps_badge_uncovered(struct epd_fast *eng, uint16_t fps_tenths,
                                              bool rotated, bool store_only, uint16_t skip_y0,
                                              uint16_t skip_y1) {
  const uint16_t w = eng->plan.width;
  const uint16_t h = eng->plan.height;
  const struct badge_geom g = prv_badge_geom(w, h);
  if (!g.valid) {
    return 0U;
  }
  uint32_t changed = 0U;

  if (eng->plan.mode == EPD_FAST_PLAN_MONO_FULL || eng->plan.mode == EPD_FAST_PLAN_MONO_TILED) {
    uint8_t row_1bpp[128];
    const uint16_t row_bytes = eng->plan.row_bytes;
    if (row_bytes > sizeof(row_1bpp)) {
      return 0U;
    }
    for (uint16_t dy = 0U; dy < g.box_h; ++dy) {
      const uint16_t uy = (uint16_t)(g.uy0 + dy);
      const uint16_t py = rotated ? (uint16_t)(h - 1U - uy) : uy;
      if (py >= skip_y0 && py <= skip_y1) {
        continue;
      }
      uint8_t *dst = eng->plan.mem.target + (uint32_t)py * row_bytes;
      memcpy(row_1bpp, dst, row_bytes);
      prv_badge_overlay_row_1bpp(row_1bpp, w, h, py, rotated, &g, fps_tenths);
      if (store_only) {
        if (memcmp(dst, row_1bpp, row_bytes) != 0) {
          epd_fast_plan_store_row_1bpp(&eng->plan, py, row_1bpp);
          changed++;
        }
      } else {
        changed += epd_fast_plan_submit_row_1bpp(&eng->plan, py, row_1bpp);
      }
    }
    return changed;
  }

  uint8_t row_2bpp[256];
  const uint16_t row_stride = (uint16_t)(w / 4U);
  if (row_stride > sizeof(row_2bpp)) {
    return 0U;
  }
  for (uint16_t dy = 0U; dy < g.box_h; ++dy) {
    const uint16_t uy = (uint16_t)(g.uy0 + dy);
    const uint16_t py = rotated ? (uint16_t)(h - 1U - uy) : uy;
    if (py >= skip_y0 && py <= skip_y1) {
      continue;
    }
    uint8_t *dst = eng->plan.mem.target + (uint32_t)py * row_stride;
    memcpy(row_2bpp, dst, row_stride);
    prv_badge_overlay_row_2bpp(row_2bpp, w, h, py, rotated, &g, fps_tenths);
    if (store_only) {
      if (memcmp(dst, row_2bpp, row_stride) != 0) {
        epd_fast_plan_store_row_2bpp(&eng->plan, py, row_2bpp);
        changed++;
      }
    } else {
      changed += epd_fast_plan_submit_row_2bpp(&eng->plan, py, row_2bpp);
    }
  }
  return changed;
}

/* Bit-reversal table for converting Pebble LSB-left 1bpp rows to controller MSB-left bytes. */
static const uint8_t s_bitrev[256] = {
  0x00U, 0x80U, 0x40U, 0xC0U, 0x20U, 0xA0U, 0x60U, 0xE0U, 0x10U, 0x90U, 0x50U, 0xD0U, 0x30U, 0xB0U,
  0x70U, 0xF0U, 0x08U, 0x88U, 0x48U, 0xC8U, 0x28U, 0xA8U, 0x68U, 0xE8U, 0x18U, 0x98U, 0x58U, 0xD8U,
  0x38U, 0xB8U, 0x78U, 0xF8U, 0x04U, 0x84U, 0x44U, 0xC4U, 0x24U, 0xA4U, 0x64U, 0xE4U, 0x14U, 0x94U,
  0x54U, 0xD4U, 0x34U, 0xB4U, 0x74U, 0xF4U, 0x0CU, 0x8CU, 0x4CU, 0xCCU, 0x2CU, 0xACU, 0x6CU, 0xECU,
  0x1CU, 0x9CU, 0x5CU, 0xDCU, 0x3CU, 0xBCU, 0x7CU, 0xFCU, 0x02U, 0x82U, 0x42U, 0xC2U, 0x22U, 0xA2U,
  0x62U, 0xE2U, 0x12U, 0x92U, 0x52U, 0xD2U, 0x32U, 0xB2U, 0x72U, 0xF2U, 0x0AU, 0x8AU, 0x4AU, 0xCAU,
  0x2AU, 0xAAU, 0x6AU, 0xEAU, 0x1AU, 0x9AU, 0x5AU, 0xDAU, 0x3AU, 0xBAU, 0x7AU, 0xFAU, 0x06U, 0x86U,
  0x46U, 0xC6U, 0x26U, 0xA6U, 0x66U, 0xE6U, 0x16U, 0x96U, 0x56U, 0xD6U, 0x36U, 0xB6U, 0x76U, 0xF6U,
  0x0EU, 0x8EU, 0x4EU, 0xCEU, 0x2EU, 0xAEU, 0x6EU, 0xEEU, 0x1EU, 0x9EU, 0x5EU, 0xDEU, 0x3EU, 0xBEU,
  0x7EU, 0xFEU, 0x01U, 0x81U, 0x41U, 0xC1U, 0x21U, 0xA1U, 0x61U, 0xE1U, 0x11U, 0x91U, 0x51U, 0xD1U,
  0x31U, 0xB1U, 0x71U, 0xF1U, 0x09U, 0x89U, 0x49U, 0xC9U, 0x29U, 0xA9U, 0x69U, 0xE9U, 0x19U, 0x99U,
  0x59U, 0xD9U, 0x39U, 0xB9U, 0x79U, 0xF9U, 0x05U, 0x85U, 0x45U, 0xC5U, 0x25U, 0xA5U, 0x65U, 0xE5U,
  0x15U, 0x95U, 0x55U, 0xD5U, 0x35U, 0xB5U, 0x75U, 0xF5U, 0x0DU, 0x8DU, 0x4DU, 0xCDU, 0x2DU, 0xADU,
  0x6DU, 0xEDU, 0x1DU, 0x9DU, 0x5DU, 0xDDU, 0x3DU, 0xBDU, 0x7DU, 0xFDU, 0x03U, 0x83U, 0x43U, 0xC3U,
  0x23U, 0xA3U, 0x63U, 0xE3U, 0x13U, 0x93U, 0x53U, 0xD3U, 0x33U, 0xB3U, 0x73U, 0xF3U, 0x0BU, 0x8BU,
  0x4BU, 0xCBU, 0x2BU, 0xABU, 0x6BU, 0xEBU, 0x1BU, 0x9BU, 0x5BU, 0xDBU, 0x3BU, 0xBBU, 0x7BU, 0xFBU,
  0x07U, 0x87U, 0x47U, 0xC7U, 0x27U, 0xA7U, 0x67U, 0xE7U, 0x17U, 0x97U, 0x57U, 0xD7U, 0x37U, 0xB7U,
  0x77U, 0xF7U, 0x0FU, 0x8FU, 0x4FU, 0xCFU, 0x2FU, 0xAFU, 0x6FU, 0xEFU, 0x1FU, 0x9FU, 0x5FU, 0xDFU,
  0x3FU, 0xBFU, 0x7FU, 0xFFU,
};

static void prv_pack_mono_row_msb(const uint8_t *src_lsb, uint16_t width, bool flip_x,
                                  uint8_t *dst_msb) {
  const uint16_t row_bytes = (uint16_t)(width / 8U);
  if (!flip_x) {
    for (uint16_t bx = 0; bx < row_bytes; ++bx) {
      /* Pebble MONO is LSB-left; controller planes are MSB-left. */
      dst_msb[bx] = s_bitrev[src_lsb[bx]];
    }
  } else {
    for (uint16_t bx = 0; bx < row_bytes; ++bx) {
      dst_msb[bx] = src_lsb[row_bytes - 1U - bx];
    }
  }
}

static uint32_t prv_ingest_buffer(struct epd_fast *eng, const struct pbl_display_buffer *buf,
                                  uint16_t y0, uint16_t y1, bool rotated, bool store_only,
                                  bool stamp_fps, uint16_t fps_tenths, uint16_t *out_start_y,
                                  uint16_t *out_end_y) {
  const uint16_t w = eng->plan.width;
  const uint16_t h = eng->plan.height;
  uint16_t start_y = y0;
  uint16_t end_y = y1 >= h ? (uint16_t)(h - 1U) : y1;
  uint32_t changed = 0U;
  if (rotated) {
    const uint16_t ry0 = (uint16_t)(h - 1U - end_y);
    const uint16_t ry1 = (uint16_t)(h - 1U - start_y);
    start_y = ry0;
    end_y = ry1;
  }
  if (out_start_y != nullptr) {
    *out_start_y = start_y;
  }
  if (out_end_y != nullptr) {
    *out_end_y = end_y;
  }
  const struct badge_geom g = stamp_fps ? prv_badge_geom(w, h) : (struct badge_geom){0};

  if (eng->format == PBL_DISPLAY_FORMAT_ARGB2222) {
    if (eng->plan.mode == EPD_FAST_PLAN_MONO_TILED || eng->plan.mode == EPD_FAST_PLAN_MONO_FULL) {
      uint8_t row_1bpp[128];
      for (uint16_t y = start_y; y <= end_y; ++y) {
        const uint16_t sy = rotated ? (uint16_t)(h - 1U - y) : y;
        const uint8_t *row = buf->data + (uint32_t)sy * buf->pitch;
        const uint16_t uy = rotated ? (uint16_t)(h - 1U - y) : y;
        if (g.valid && uy >= g.uy0 && uy < (uint16_t)(g.uy0 + g.box_h) &&
            eng->plan.row_bytes <= sizeof(row_1bpp)) {
          epd_fast_plan_argb2222_row_to_1bpp(row, w, y, rotated, row_1bpp);
          prv_badge_overlay_row_1bpp(row_1bpp, w, h, y, rotated, &g, fps_tenths);
          if (store_only) {
            if (memcmp(eng->plan.mem.target + (uint32_t)y * eng->plan.row_bytes, row_1bpp,
                       eng->plan.row_bytes) != 0) {
              epd_fast_plan_store_row_1bpp(&eng->plan, y, row_1bpp);
              changed++;
            }
          } else {
            changed += epd_fast_plan_submit_row_1bpp(&eng->plan, y, row_1bpp);
          }
        } else if (store_only && eng->plan.row_bytes <= sizeof(row_1bpp)) {
          epd_fast_plan_argb2222_row_to_1bpp(row, w, y, rotated, row_1bpp);
          if (memcmp(eng->plan.mem.target + (uint32_t)y * eng->plan.row_bytes, row_1bpp,
                     eng->plan.row_bytes) != 0) {
            epd_fast_plan_store_row_1bpp(&eng->plan, y, row_1bpp);
            changed++;
          }
        } else if (store_only) {
          epd_fast_plan_store_row_argb2222(&eng->plan, y, row, rotated);
          changed++;
        } else {
          changed += epd_fast_plan_submit_row_argb2222(&eng->plan, y, row, rotated);
        }
      }
      return changed;
    }

    uint8_t row_2bpp[256];
    const uint16_t row_stride = (uint16_t)(w / 4U);
    for (uint16_t y = start_y; y <= end_y; ++y) {
      const uint16_t sy = rotated ? (uint16_t)(h - 1U - y) : y;
      const uint8_t *row = buf->data + (uint32_t)sy * buf->pitch;
      const uint16_t uy = rotated ? (uint16_t)(h - 1U - y) : y;
      if (g.valid && uy >= g.uy0 && uy < (uint16_t)(g.uy0 + g.box_h) &&
          row_stride <= sizeof(row_2bpp)) {
        if (!rotated) {
          for (uint16_t k = 0; k < row_stride; ++k) {
            const uint8_t *q = row + k * 4U;
            row_2bpp[k] = (uint8_t)(epd_fast_argb2222_to_shade(q[0]) |
                                    (epd_fast_argb2222_to_shade(q[1]) << 2) |
                                    (epd_fast_argb2222_to_shade(q[2]) << 4) |
                                    (epd_fast_argb2222_to_shade(q[3]) << 6));
          }
        } else {
          for (uint16_t k = 0; k < row_stride; ++k) {
            const uint16_t rx = (uint16_t)(w - 1U - k * 4U);
            row_2bpp[k] = (uint8_t)(epd_fast_argb2222_to_shade(row[rx]) |
                                    (epd_fast_argb2222_to_shade(row[rx - 1U]) << 2) |
                                    (epd_fast_argb2222_to_shade(row[rx - 2U]) << 4) |
                                    (epd_fast_argb2222_to_shade(row[rx - 3U]) << 6));
          }
        }
        prv_badge_overlay_row_2bpp(row_2bpp, w, h, y, rotated, &g, fps_tenths);
        if (store_only) {
          if (memcmp(eng->plan.mem.target + (uint32_t)y * row_stride, row_2bpp, row_stride) != 0) {
            epd_fast_plan_store_row_2bpp(&eng->plan, y, row_2bpp);
            changed++;
          }
        } else {
          changed += epd_fast_plan_submit_row_2bpp(&eng->plan, y, row_2bpp);
        }
      } else if (store_only) {
        epd_fast_plan_store_row_argb2222(&eng->plan, y, row, rotated);
        changed++;
      } else {
        changed += epd_fast_plan_submit_row_argb2222(&eng->plan, y, row, rotated);
      }
    }
    return changed;
  }

  /* PBL_DISPLAY_FORMAT_MONO (with optional 4-level text detail overlay in 4-shade modes). */
  alignas(4) uint8_t msb_row[128];
  uint8_t detail_row[256];
  uint8_t row_2bpp[256];
  const bool mono_plan =
      (eng->plan.mode == EPD_FAST_PLAN_MONO_FULL || eng->plan.mode == EPD_FAST_PLAN_MONO_TILED);
  const bool use_detail = (buf->detail != nullptr) && buf->detail->grey && !mono_plan &&
                          ((uint32_t)w / 4U <= sizeof(detail_row));

  for (uint16_t y = start_y; y <= end_y; ++y) {
    const uint16_t sy = rotated ? (uint16_t)(h - 1U - y) : y;
    const uint8_t *src = buf->data + (uint32_t)sy * buf->pitch;
    prv_pack_mono_row_msb(src, w, rotated, msb_row);

    const bool has_levels = use_detail && buf->detail->row(buf->detail, sy, detail_row);
    if (has_levels || (store_only && !mono_plan)) {
      /*
       * Combine 1-bit frame with 2bpp detail (0=use mono, 1=light grey -> shade 2,
       * 2=dark grey -> shade 1, 3=black -> shade 0).
       */
      const uint16_t row_stride = (uint16_t)(w / 4U);
      if (!has_levels) {
        epd_fast_plan_expand_row(msb_row, row_2bpp, eng->plan.row_bytes);
      } else {
        for (uint16_t g_idx = 0; g_idx < row_stride; ++g_idx) {
          uint8_t out = 0U;
          for (unsigned k = 0; k < 4U; ++k) {
            const uint16_t x = (uint16_t)(g_idx * 4U + k);
            const uint16_t sx = rotated ? (uint16_t)(w - 1U - x) : x;
            const uint8_t det = (uint8_t)((detail_row[sx >> 2] >> ((sx & 3U) * 2U)) & 3U);
            uint8_t shade;
            if (det == 1U) {
              shade = 2U; /* light gray */
            } else if (det == 2U) {
              shade = 1U; /* dark gray */
            } else if (det == 3U) {
              shade = 0U; /* black */
            } else {
              shade = ((msb_row[x >> 3] & (0x80U >> (x & 7U))) != 0U) ? 3U : 0U;
            }
            out |= (uint8_t)(shade << (k * 2U));
          }
          row_2bpp[g_idx] = out;
        }
      }
      if (g.valid) {
        prv_badge_overlay_row_2bpp(row_2bpp, w, h, y, rotated, &g, fps_tenths);
      }
      if (store_only) {
        if (memcmp(eng->plan.mem.target + (uint32_t)y * row_stride, row_2bpp, row_stride) != 0) {
          epd_fast_plan_store_row_2bpp(&eng->plan, y, row_2bpp);
          changed++;
        }
      } else {
        changed += epd_fast_plan_submit_row_2bpp(&eng->plan, y, row_2bpp);
      }
    } else {
      if (g.valid) {
        prv_badge_overlay_row_1bpp(msb_row, w, h, y, rotated, &g, fps_tenths);
      }
      if (store_only) {
        if (!mono_plan || memcmp(eng->plan.mem.target + (uint32_t)y * eng->plan.row_bytes, msb_row,
                                 eng->plan.row_bytes) != 0) {
          epd_fast_plan_store_row_1bpp(&eng->plan, y, msb_row);
          changed++;
        }
      } else {
        changed += epd_fast_plan_submit_row_1bpp(&eng->plan, y, msb_row);
      }
    }
  }
  return changed;
}

/* Caller holds io_lock (lock NOT held on entry or exit). */
static int prv_finish_inflight_io(struct epd_fast *eng) {
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  const bool inflight = eng->scan_inflight;
  const uint64_t t0 = eng->inflight_start_ms;
  pbl_mutex_unlock(&eng->lock);
  if (!inflight) {
    return 0;
  }
  const int ret = eng->ops->scan_wait(eng->ops_ctx);
  const uint32_t busy_ms = (uint32_t)(pbl_uptime_ms() - t0);
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  eng->scan_inflight = false;
  eng->stats.busy_ms += busy_ms;
  eng->stats.total_ms += busy_ms;
  pbl_mutex_unlock(&eng->lock);
  return ret;
}

/*
 * While an async DRF is scanning on the panel, sleep on wake until either a new frame arrives
 * (so prepare_masks + commit can overlap with the rest of BUSY) or the panel finishes BUSY.
 * Returns true if woken early by a frame/clean/disable while BUSY is still active.
 */
static bool prv_wait_inflight_or_frame_io(struct epd_fast *eng) {
  while (eng->ops->scan_busy(eng->ops_ctx)) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    const bool wake_now = !eng->enabled || eng->clean_pending || eng->du_pending ||
                          (eng->frame_dirty && epd_fast_plan_busy(&eng->plan));
    pbl_mutex_unlock(&eng->lock);
    if (wake_now) {
      return true;
    }
    // A stuck BUSY must reach the driver's bounded scan_wait and recovery path.
    if (pbl_uptime_ms() - eng->inflight_start_ms >= 5000U) {
      break;
    }
    if (eng->ops->scan_wait_event) {
      eng->ops->scan_wait_event(eng->ops_ctx, &eng->wake);
    } else {
      (void)pbl_sem_take(&eng->wake, PBL_MSEC(1U));
    }
  }
  return false;
}

/* Caller holds io_lock (lock NOT held on entry or exit). */
static void prv_leave_fast_full_io(struct epd_fast *eng) {
  (void)prv_finish_inflight_io(eng);
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  const bool in_fast = eng->in_fast;
  const bool du_powered = eng->du_powered;
  const bool analog_on = eng->analog_on;
  pbl_mutex_unlock(&eng->lock);
  if (!in_fast && !du_powered) {
    return;
  }
  if (in_fast && analog_on && eng->ops->analog_power != nullptr) {
    (void)eng->ops->analog_power(eng->ops_ctx, false);
  }
  if (eng->ops->leave_fast != nullptr) {
    (void)eng->ops->leave_fast(eng->ops_ctx);
  }
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  eng->analog_on = false;
  eng->in_fast = false;
  eng->du_powered = false;
  eng->ram_known = false;
  pbl_mutex_unlock(&eng->lock);
}

/*
 * Idle power-down after idle_off_ms: when the controller supports analog_power() (SSD1681,
 * SSD1677), drop analog boost rails while keeping the volatile LUT and RAM planes warm so the
 * next button press wakes in ~15 ms without a hardware reset. Controllers without separate
 * analog_power (UC8279, UC8253) leave fast/DU mode via POF.
 */
static void prv_idle_power_off_io(struct epd_fast *eng) {
  (void)prv_finish_inflight_io(eng);
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  const bool in_fast = eng->in_fast;
  const bool du_powered = eng->du_powered;
  const bool analog_on = eng->analog_on;
  pbl_mutex_unlock(&eng->lock);
  if (!in_fast && !du_powered) {
    return;
  }
  if (in_fast && eng->ops->analog_power != nullptr) {
    if (analog_on) {
      (void)eng->ops->analog_power(eng->ops_ctx, false);
      (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
      eng->analog_on = false;
      pbl_mutex_unlock(&eng->lock);
    }
    return;
  }
  prv_leave_fast_full_io(eng);
}

struct epd_fast_done {
  bool notify;
  bool need_yield;
  uint32_t seq;
  int status;
};

/* Fire pending async frame completion outside all locks (exact once per ASYNC submit). */
static void prv_notify_complete(struct epd_fast *eng, bool match_seq, uint32_t seq, int status) {
  if (eng->ops->notify_complete == nullptr) {
    return;
  }
  bool fire = false;
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (eng->complete_pending && (!match_seq || eng->submit_seq == seq)) {
    eng->complete_pending = false;
    fire = true;
  }
  pbl_mutex_unlock(&eng->lock);
  if (fire) {
    eng->ops->notify_complete(eng->ops_ctx, status);
  }
}

/* Caller holds io_lock; lock is acquired briefly around plan upload & seed, then released for wait.
 */
static int prv_do_clean(struct epd_fast *eng, struct epd_fast_done *done) {
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled || !eng->clean_pending) {
    eng->clean_pending = false;
    done->notify = true;
    done->seq = eng->submit_seq;
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }
  const bool need_leave = eng->in_fast || eng->du_powered;
  pbl_mutex_unlock(&eng->lock);

  if (need_leave) {
    prv_leave_fast_full_io(eng);
  }

  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled || !eng->clean_pending) {
    eng->clean_pending = false;
    done->notify = true;
    done->seq = eng->submit_seq;
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }
  const uint32_t done_seq = eng->submit_seq;
  int ret = eng->ops->full_clean_start(eng->ops_ctx, &eng->plan);
  eng->ram_known = false;
  eng->clean_pending = false;
  eng->du_pending = false;
  eng->du_force_clear = false;
  if (ret == 0) {
    /*
     * Seed optical state from the exact binary frame now refreshing and reset clean counters
     * before releasing lock, so submits arriving during the 1.4-2.0 s BUSY wait never block
     * KernelMain, diff cleanly, and cannot re-arm a duplicate periodic clean.
     */
    epd_fast_plan_seed_from_target(&eng->plan);
    eng->frame_dirty = false;
    eng->fast_dirty = false;
    eng->scans_since_clean = 0U;
    eng->last_clean_ms = pbl_uptime_ms();
  } else {
    eng->stats.failures++;
    eng->plan.seeded = false;
    eng->frame_dirty = false;
    PBL_LOG_ERR("%s full clean start failed (%d)", eng->name, ret);
  }
  pbl_mutex_unlock(&eng->lock);

  if (ret != 0) {
    done->notify = true;
    done->seq = done_seq;
    done->status = ret;
    return ret;
  }

  ret = eng->ops->full_clean_wait(eng->ops_ctx);

  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (ret == 0) {
    eng->stats.cleans++;
    eng->scans_since_clean = 0U;
    eng->last_clean_ms = pbl_uptime_ms();
    eng->fps_ring_count = 0U;
    eng->fps_ring_head = 0U;
    eng->stats.fps_tenths = 0U;
    eng->shown_fps_tenths = 0U;
    eng->last_fps_hud_ms = 0U;
  } else {
    eng->stats.failures++;
    eng->plan.seeded = false;
    eng->frame_dirty = false;
    PBL_LOG_ERR("%s full clean wait failed (%d)", eng->name, ret);
  }
  pbl_mutex_unlock(&eng->lock);
  done->notify = true;
  done->seq = done_seq;
  done->status = ret;
  return ret;
}

/*
 * Caller holds io_lock (lock NOT held on entry or exit). Executes one balanced differential DU
 * refresh (~220 ms, no B/W flash) for discrete UI / menus and watchface entry/exit transitions.
 */
static int prv_do_du(struct epd_fast *eng, struct epd_fast_done *done) {
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled || !eng->plan.seeded || eng->clean_pending || !eng->du_pending) {
    eng->du_pending = false;
    eng->du_force_clear = false;
    if (!eng->clean_pending) {
      done->notify = true;
      done->seq = eng->submit_seq;
    }
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }
  const bool was_in_fast = eng->in_fast;
  pbl_mutex_unlock(&eng->lock);

  /* Power-cycle out of custom-LUT fast mode so OTP DU reloads factory rails cleanly. */
  if (was_in_fast) {
    prv_leave_fast_full_io(eng);
  }

  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled || !eng->plan.seeded || eng->clean_pending || !eng->du_pending) {
    eng->du_pending = false;
    eng->du_force_clear = false;
    if (!eng->clean_pending) {
      done->notify = true;
      done->seq = eng->submit_seq;
    }
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }
  const uint32_t done_seq = eng->submit_seq;
  const bool force_clear = eng->du_force_clear || eng->fast_dirty;
  const uint64_t t0 = pbl_uptime_ms();
  int ret = eng->ops->du_refresh_start(eng->ops_ctx, &eng->plan, force_clear);
  eng->du_pending = false;
  eng->du_force_clear = false;
  eng->ram_known = false;
  if (ret == 0) {
    epd_fast_plan_seed_from_target(&eng->plan);
    eng->frame_dirty = false;
    eng->in_fast = false;
    eng->du_powered = true;
    if (force_clear) {
      eng->fast_dirty = false;
      // A DU settles motion but does not run the panel's full cleaning waveform.
      if (!eng->plan.mem.pixels) {
        eng->scans_since_clean = 0U;
        eng->last_clean_ms = pbl_uptime_ms();
      }
    }
  } else {
    eng->stats.failures++;
    eng->plan.seeded = false;
    eng->plan.pending = 0U;
    eng->plan.hold_end_pending = false;
    eng->frame_dirty = false;
    PBL_LOG_ERR("%s DU refresh start failed (%d)", eng->name, ret);
  }
  pbl_mutex_unlock(&eng->lock);

  if (ret != 0) {
    prv_leave_fast_full_io(eng);
    done->notify = true;
    done->seq = done_seq;
    done->status = ret;
    return ret;
  }

  const uint64_t t_wait0 = pbl_uptime_ms();
  ret = eng->ops->du_refresh_wait(eng->ops_ctx);
  const uint64_t t_end = pbl_uptime_ms();

  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (ret == 0) {
    eng->stats.du_scans++;
    eng->stats.upload_ms += (uint32_t)(t_wait0 - t0);
    eng->stats.busy_ms += (uint32_t)(t_end - t_wait0);
    eng->stats.total_ms += (uint32_t)(t_end - t0);
    prv_fps_record(eng, t_end);
  } else {
    eng->stats.failures++;
    eng->plan.seeded = false;
    eng->plan.pending = 0U;
    eng->plan.hold_end_pending = false;
    eng->frame_dirty = false;
    PBL_LOG_ERR("%s DU refresh wait failed (%d)", eng->name, ret);
  }
  pbl_mutex_unlock(&eng->lock);
  if (ret != 0) {
    prv_leave_fast_full_io(eng);
  }
  done->notify = true;
  done->seq = done_seq;
  done->status = ret;
  return ret;
}

/* Caller holds io_lock (lock NOT held on entry or exit). */
static int prv_step_once(struct epd_fast *eng, struct epd_fast_done *done) {
  const uint16_t h = eng->plan.height;

  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled || !eng->plan.seeded || eng->clean_pending || eng->du_pending ||
      (eng->plan.pending == 0U && !eng->plan.hold_end_pending)) {
    if (!eng->clean_pending && !eng->du_pending) {
      done->notify = true;
      done->seq = eng->submit_seq;
    }
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }

  /* Enforce minimum drive-pair period (default 30 ms = 33.3 FPS safety floor). */
  const uint16_t min_period = eng->min_pair_period_ms;
  const uint64_t last_scan_start = eng->last_scan_start_ms;
  uint32_t wait_ms = 0U;
  if (last_scan_start != 0U && min_period != 0U) {
    const uint64_t now = pbl_uptime_ms();
    const uint64_t elapsed = now - last_scan_start;
    if (elapsed < min_period) {
      wait_ms = (uint32_t)(min_period - elapsed);
    }
  }
  const uint8_t fr = eng->frame_rate;
  const uint8_t strength = eng->strength;
  const bool in_fast = eng->in_fast;
  const bool du_powered = eng->du_powered;
  const bool analog_on = eng->analog_on;
  const bool inflight = eng->scan_inflight;
  const bool pair_hold = eng->plan.cfg.pair_hold;
  uint32_t fail_seq = eng->submit_seq;
  pbl_mutex_unlock(&eng->lock);

  int ret = 0;
  bool waited_for_busy = false;
  if (inflight) {
    if (pair_hold || eng->ops->prepare_masks == nullptr) {
      ret = prv_finish_inflight_io(eng);
      if (ret != 0) {
        goto fail;
      }
    } else {
      /* Overlap App rendering with in-flight BUSY; wake early when a new frame arrives. */
      (void)prv_wait_inflight_or_frame_io(eng);
    }
  } else if (wait_ms != 0U) {
    pbl_sleep_ms(wait_ms);
    waited_for_busy = wait_ms >= 2U;
  }

  bool entered_fast = false;
  bool powered_analog = false;
  if (!in_fast) {
    /* Power-cycle out of DU mode so enter_fast configures custom source rails before PON. */
    if (du_powered) {
      prv_leave_fast_full_io(eng);
    }
    ret = eng->ops->enter_fast(eng->ops_ctx, fr, strength);
    if (ret != 0) {
      goto fail;
    }
    entered_fast = true;
  } else if (!analog_on && eng->ops->analog_power != nullptr) {
    ret = eng->ops->analog_power(eng->ops_ctx, true);
    if (ret != 0) {
      goto fail;
    }
    powered_analog = true;
  }

  const uint64_t scan_start = pbl_uptime_ms();

  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (entered_fast) {
    eng->in_fast = true;
    eng->du_powered = false;
    eng->analog_on = true;
    eng->ram_known = false;
  } else if (powered_analog) {
    eng->analog_on = true;
  }
  if (!eng->enabled || !eng->plan.seeded || eng->clean_pending || eng->du_pending) {
    if (!eng->clean_pending && !eng->du_pending) {
      done->notify = true;
      done->seq = eng->submit_seq;
    }
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }
  uint16_t used_first = h, used_last = 0U;
  const uint32_t cur_driven = epd_fast_plan_scan_bounds(&eng->plan, false, &used_first, &used_last);
  if (cur_driven == 0U && !eng->plan.hold_end_pending) {
    done->notify = true;
    done->seq = eng->submit_seq;
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }

  const bool carried_frame = eng->frame_dirty;
  const uint32_t done_seq = eng->submit_seq;
  fail_seq = done_seq;
  eng->frame_dirty = false;

  /* Compute minimal dirty row span so untouched rows remain 0 in both controller planes. */
  uint16_t u0, u1;
  if (!eng->ram_known || eng->ram_volatile) {
    u0 = 0U;
    u1 = (uint16_t)(h - 1U);
  } else if (cur_driven == 0U) {
    if (eng->ram_first > eng->ram_last) {
      u0 = 0U;
      u1 = 0U;
    } else {
      u0 = eng->ram_first;
      u1 = eng->ram_last;
    }
  } else {
    u0 = (eng->ram_first <= eng->ram_last) ? PBL_MIN(eng->ram_first, used_first) : used_first;
    u1 = (eng->ram_first <= eng->ram_last) ? PBL_MAX(eng->ram_last, used_last) : used_last;
  }
  u0 = prv_align_down(u0, eng->align_rows);
  u1 = prv_align_up(u1, eng->align_rows, (uint16_t)(h - 1U));

  const bool need_upload = (cur_driven != 0U || !eng->ram_known || eng->ram_first <= eng->ram_last);
  const bool do_pair = eng->plan.cfg.pair_hold && cur_driven != 0U;
  const bool split_io = (eng->ops->prepare_masks != nullptr && !do_pair);
  const bool async_scan = split_io && eng->ops->scan_start != nullptr &&
                          eng->ops->scan_busy != nullptr && eng->ops->scan_wait != nullptr;
  const uint64_t up0 = pbl_uptime_ms();
  uint32_t prep_ms = 0U, commit_ms = 0U, spi_ms = 0U;
  if (split_io) {
    if (need_upload || cur_driven == 0U) {
      eng->ops->prepare_masks(eng->ops_ctx, &eng->plan, u0, u1, false,
                              !eng->ram_known || eng->ram_volatile);
    }
    const uint64_t t_prep = pbl_uptime_ms();
    prep_ms = (uint32_t)(t_prep - up0);
    eng->ram_known = !eng->ram_volatile;
    eng->ram_first = cur_driven != 0U ? used_first : h;
    eng->ram_last = cur_driven != 0U ? used_last : 0U;
    /*
     * Commit and release lock before waiting for prior BUSY / running SPI so KernelMain submits
     * never stall on SPI and diff cleanly against the post-scan optical state.
     */
    epd_fast_plan_commit(&eng->plan, cur_driven != 0U, false);
    const uint64_t t_commit = pbl_uptime_ms();
    commit_ms = (uint32_t)(t_commit - t_prep);
    pbl_mutex_unlock(&eng->lock);

    const uint64_t tw1 = pbl_uptime_ms();
    ret = prv_finish_inflight_io(eng);
    if (ret != 0) {
      goto fail;
    }
    if ((pbl_uptime_ms() - tw1) >= 2U) {
      waited_for_busy = true;
    }
    if (async_scan && min_period != 0U && last_scan_start != 0U) {
      const uint64_t elapsed = pbl_uptime_ms() - last_scan_start;
      if (elapsed < min_period) {
        const uint32_t pad_ms = (uint32_t)(min_period - elapsed);
        pbl_sleep_ms(pad_ms);
        if (pad_ms >= 2U) {
          waited_for_busy = true;
        }
      }
    }

    const uint64_t t_spi0 = pbl_uptime_ms();
    if (need_upload) {
      ret = eng->ops->upload_masks(eng->ops_ctx, nullptr, u0, u1, false);
      if (ret != 0) {
        goto fail;
      }
    }
    spi_ms = (uint32_t)(pbl_uptime_ms() - t_spi0);

    if (async_scan) {
      const uint64_t t_drf = pbl_uptime_ms();
      ret = eng->ops->scan_start(eng->ops_ctx, u0, u1);
      if (ret != 0) {
        goto fail;
      }
      (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
      eng->scan_inflight = true;
      eng->inflight_start_ms = t_drf;
      eng->last_scan_start_ms = t_drf;
      eng->fast_dirty = true;
      eng->stats.scans++;
      eng->scans_since_clean++;
      eng->stats.upload_ms += prep_ms + commit_ms + spi_ms;
      eng->stats.prep_ms += prep_ms;
      eng->stats.commit_ms += commit_ms;
      eng->stats.spi_ms += spi_ms;
      eng->stats.total_ms += spi_ms;
      eng->stats.last_u0 = u0;
      eng->stats.last_u1 = u1;
      if (carried_frame) {
        prv_fps_record(eng, t_drf);
      }
      const bool need_yield = !waited_for_busy || (t_drf - eng->last_yield_ms) >= 250U;
      if (need_yield) {
        eng->last_yield_ms = t_drf;
      }
      pbl_mutex_unlock(&eng->lock);
      /* Unblock Compositor after releasing io_lock so App renders next frame during panel BUSY. */
      done->need_yield = need_yield;
      done->notify = true;
      done->seq = done_seq;
      done->status = 0;
      return 0;
    }
  } else {
    if (need_upload) {
      ret = eng->ops->upload_masks(eng->ops_ctx, &eng->plan, u0, u1, false);
      if (ret != 0) {
        pbl_mutex_unlock(&eng->lock);
        goto fail;
      }
    }
    eng->ram_known = !eng->ram_volatile;
    eng->ram_first = cur_driven != 0U ? used_first : h;
    eng->ram_last = cur_driven != 0U ? used_last : 0U;
    if (!do_pair) {
      /*
       * Commit before releasing lock so submits arriving during BUSY diff against the post-scan
       * optical state and never block KernelMain.
       */
      epd_fast_plan_commit(&eng->plan, cur_driven != 0U, false);
      pbl_mutex_unlock(&eng->lock);
    }
  }
  const uint64_t up1 = pbl_uptime_ms();

  ret = eng->ops->scan_once(eng->ops_ctx, u0, u1);
  if (ret != 0) {
    if (do_pair) {
      pbl_mutex_unlock(&eng->lock);
    }
    goto fail;
  }
  const uint64_t b1 = pbl_uptime_ms();
  uint32_t upload_ms = (uint32_t)(up1 - up0);
  uint32_t busy_ms = (uint32_t)(b1 - up1);

  /* Immediate PAIR HOLD follow-up scan right after primary drive (no sleep between them). */
  if (do_pair) {
    uint16_t f_first = h, f_last = 0U;
    const uint32_t f_driven = epd_fast_plan_scan_bounds(&eng->plan, true, &f_first, &f_last);
    uint16_t fu0, fu1;
    if (eng->full_hold_upload || !eng->ram_known || eng->ram_volatile) {
      fu0 = 0U;
      fu1 = (uint16_t)(h - 1U);
    } else if (f_driven == 0U) {
      fu0 = eng->ram_first;
      fu1 = eng->ram_last;
    } else {
      fu0 = PBL_MIN(eng->ram_first, f_first);
      fu1 = PBL_MAX(eng->ram_last, f_last);
    }
    fu0 = prv_align_down(fu0, eng->align_rows);
    fu1 = prv_align_up(fu1, eng->align_rows, (uint16_t)(h - 1U));

    const uint64_t fup0 = pbl_uptime_ms();
    ret = eng->ops->upload_masks(eng->ops_ctx, &eng->plan, fu0, fu1, true);
    if (ret != 0) {
      pbl_mutex_unlock(&eng->lock);
      goto fail;
    }
    const uint64_t fup1 = pbl_uptime_ms();
    eng->ram_known = !eng->ram_volatile;
    eng->ram_first = f_driven != 0U ? f_first : h;
    eng->ram_last = f_driven != 0U ? f_last : 0U;

    /* Commit the pair now and release lock so KernelMain can ingest the next frame during BUSY. */
    epd_fast_plan_commit(&eng->plan, true, true);
    pbl_mutex_unlock(&eng->lock);

    ret = eng->ops->scan_once(eng->ops_ctx, fu0, fu1);
    if (ret != 0) {
      goto fail;
    }
    const uint64_t fb1 = pbl_uptime_ms();
    upload_ms += (uint32_t)(fup1 - fup0);
    busy_ms += (uint32_t)(fb1 - fup1);
  }

  const uint64_t scan_end = pbl_uptime_ms();
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  eng->last_scan_start_ms = scan_start;
  eng->fast_dirty = true;
  eng->stats.scans++;
  if (do_pair) {
    eng->stats.pair_scans++;
  }
  eng->scans_since_clean++;
  eng->stats.upload_ms += upload_ms;
  eng->stats.prep_ms += prep_ms;
  eng->stats.commit_ms += commit_ms;
  eng->stats.spi_ms += spi_ms;
  eng->stats.busy_ms += busy_ms;
  eng->stats.total_ms += (uint32_t)(scan_end - scan_start);
  eng->stats.last_u0 = u0;
  eng->stats.last_u1 = u1;
  if (carried_frame) {
    prv_fps_record(eng, scan_end);
  }
  pbl_mutex_unlock(&eng->lock);
  done->notify = true;
  done->seq = done_seq;
  done->status = 0;
  return 0;

fail:
  prv_leave_fast_full_io(eng);
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  eng->stats.failures++;
  eng->plan.seeded = false;
  eng->plan.pending = 0U;
  eng->plan.hold_end_pending = false;
  eng->frame_dirty = false;
  PBL_LOG_ERR("%s fast scan failed (%d)", eng->name, ret);
  pbl_mutex_unlock(&eng->lock);
  done->notify = true;
  done->seq = fail_seq;
  done->status = ret;
  return ret;
}

static void prv_scan_thread(void *arg) {
  struct epd_fast *eng = arg;
  for (;;) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    const bool enabled = eng->enabled;
    const bool work =
        (enabled && (eng->clean_pending || eng->du_pending || epd_fast_plan_busy(&eng->plan))) ||
        eng->scan_inflight;
    const bool need_idle_timer =
        !work && (eng->in_fast || eng->du_powered) &&
        (eng->in_fast && eng->ops->analog_power != nullptr ? eng->analog_on : true);
    const bool need_idle_clean = !work && !need_idle_timer && enabled && eng->plan.seeded &&
                                 eng->idle_clean_scans != 0U &&
                                 eng->scans_since_clean >= eng->idle_clean_scans;
    const uint16_t idle_clean_ms = eng->idle_clean_ms ? eng->idle_clean_ms : 2500U;
    pbl_mutex_unlock(&eng->lock);

    pbl_timeout_t wait;
    if (work) {
      wait = PBL_NO_WAIT;
    } else if (need_idle_timer) {
      wait = PBL_MSEC(eng->idle_off_ms);
    } else if (need_idle_clean) {
      wait = PBL_MSEC(idle_clean_ms);
    } else {
      wait = PBL_FOREVER;
    }
    const int woken = pbl_sem_take(&eng->wake, wait);

    struct epd_fast_done done = {0};
    (void)pbl_mutex_lock(&eng->io_lock, PBL_FOREVER);
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    bool do_clean = eng->enabled && eng->clean_pending;
    const bool do_du = !do_clean && eng->enabled && eng->plan.seeded && eng->du_pending;
#ifdef CONFIG_READER_GREY
    // Most menus stamp zero in their settling frame. For a keyboard or animation that
    // simply stops, update the badge once before powering down. Never count it as a frame.
    if (woken != 0 && need_idle_timer && eng->enabled && !do_clean && !do_du &&
        !eng->scan_inflight && eng->plan.seeded && !epd_fast_plan_busy(&eng->plan) &&
        eng->fps_overlay && eng->last_drawn_fps_tenths != UINT16_MAX &&
        eng->last_drawn_fps_tenths != 0U) {
      prv_stamp_fps_badge_uncovered(eng, 0U, eng->fps_rotated, false, 1U, 0U);
      eng->last_drawn_fps_tenths = 0U;
      eng->shown_fps_tenths = 0U;
    }
#endif
    const bool do_step = !do_clean && !do_du && eng->enabled && epd_fast_plan_busy(&eng->plan);
    const bool do_finish = !do_clean && !do_du && !do_step && eng->scan_inflight;
    const bool do_idle = !do_clean && !do_du && !do_step && !do_finish && woken != 0 &&
                         need_idle_timer && (eng->in_fast || eng->du_powered) &&
                         (!eng->in_fast || eng->ops->analog_power == nullptr || eng->analog_on);
    if (!do_clean && !do_du && !do_step && !do_finish && !do_idle && woken != 0 &&
        need_idle_clean && eng->enabled && eng->plan.seeded && eng->idle_clean_scans != 0U &&
        eng->scans_since_clean >= eng->idle_clean_scans) {
      eng->clean_pending = true;
      do_clean = true;
    }
    const uint32_t snap_seq = eng->submit_seq;
    if (do_clean || do_du || do_step || do_finish) {
      eng->in_flight = true;
    }
    pbl_mutex_unlock(&eng->lock);

    if (do_clean) {
      (void)prv_do_clean(eng, &done);
    } else if (do_du) {
      (void)prv_do_du(eng, &done);
    } else if (do_step) {
      (void)prv_step_once(eng, &done);
    } else if (do_finish) {
      /* Finish final async DRF cleanly, unless a new frame arrives first so we can pipeline it. */
      if (!prv_wait_inflight_or_frame_io(eng)) {
        const int ret = prv_finish_inflight_io(eng);
        if (ret != 0) {
          prv_leave_fast_full_io(eng);
          (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
          eng->stats.failures++;
          eng->plan.seeded = false;
          eng->plan.pending = 0U;
          eng->plan.hold_end_pending = false;
          eng->frame_dirty = false;
          PBL_LOG_ERR("%s async scan wait failed (%d)", eng->name, ret);
          pbl_mutex_unlock(&eng->lock);
        }
        done.notify = true;
        done.seq = snap_seq;
        done.status = ret;
      }
    } else {
      if (do_idle) {
        prv_idle_power_off_io(eng);
        (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
        eng->stats.fps_tenths = prv_fps_compute(eng, pbl_uptime_ms());
        pbl_mutex_unlock(&eng->lock);
      }
      done.notify = true;
      done.seq = snap_seq;
      done.status = 0;
    }
    if (do_clean || do_du || do_step || do_finish) {
      (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
      eng->in_flight = false;
      pbl_mutex_unlock(&eng->lock);
    }
    pbl_mutex_unlock(&eng->io_lock);

    if (done.notify) {
      prv_notify_complete(eng, true, done.seq, done.status);
    }
    if (done.need_yield) {
      pbl_sleep_ms(2U);
    }
  }
}

int epd_fast_init(struct epd_fast *eng, const struct epd_fast_config *cfg) {
  if (eng == nullptr || cfg == nullptr || cfg->ops == nullptr ||
      cfg->ops->full_clean_start == nullptr || cfg->ops->full_clean_wait == nullptr ||
      cfg->ops->enter_fast == nullptr || cfg->ops->upload_masks == nullptr ||
      cfg->ops->scan_once == nullptr || cfg->thread_stack == nullptr ||
      cfg->thread_stack_size == 0U) {
    return -EINVAL;
  }
  memset(eng, 0, sizeof(*eng));
  if (!epd_fast_plan_init(&eng->plan, cfg->mode, cfg->width, cfg->height, cfg->pool_slots,
                          cfg->gray_cfg, &cfg->buffers)) {
    return -EINVAL;
  }
  pbl_mutex_init(&eng->io_lock);
  pbl_mutex_init(&eng->lock);
  pbl_sem_init(&eng->wake, 0, 1);
  eng->ops = cfg->ops;
  eng->ops_ctx = cfg->ops_ctx;
  eng->name = cfg->name ? cfg->name : "epd";
  eng->format = cfg->format;
  eng->align_rows = cfg->align_rows ? cfg->align_rows : 1U;
  eng->frame_rate = cfg->frame_rate;
  eng->strength = cfg->strength;
  eng->min_pair_period_ms = cfg->min_pair_period_ms ? cfg->min_pair_period_ms : 30U;
  eng->idle_off_ms = cfg->idle_off_ms ? cfg->idle_off_ms : 750U;
  eng->clean_after_scans = cfg->clean_after_scans;
  eng->idle_clean_scans = cfg->idle_clean_scans;
  eng->idle_clean_ms = cfg->idle_clean_ms ? cfg->idle_clean_ms : 2500U;
  eng->clean_interval_s = cfg->clean_interval_s;
  eng->full_hold_upload = cfg->full_hold_upload;
  eng->ram_volatile = cfg->ram_volatile;
  eng->du_enabled = (cfg->ops->du_refresh_start != nullptr && cfg->ops->du_refresh_wait != nullptr);
#ifdef CONFIG_RELEASE
  eng->fps_overlay = false;
#else
  eng->fps_overlay = true;
#endif
  eng->last_drawn_fps_tenths = UINT16_MAX;

  const struct pbl_thread_attr attr = {
    .name = "EpdFast",
    .entry = prv_scan_thread,
    .arg = eng,
    .prio = CONFIG_KERNEL_MAIN_THREAD_PRIO,
    .privileged = true,
    .stack = cfg->thread_stack,
    .stack_size = cfg->thread_stack_size,
  };
  const int ret = pbl_thread_create(&eng->thread, &attr);
  if (ret != 0) {
    return ret;
  }
  eng->ready = true;
  eng->enabled = true;
  s_active_engine = eng;
  return 0;
}

enum epd_fast_submit_result epd_fast_submit(struct epd_fast *eng,
                                            const struct pbl_display_buffer *buf, uint16_t y0,
                                            uint16_t y1, bool rotated) {
  if (!eng->ready) {
    return EPD_FAST_SUBMIT_DISABLED;
  }
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled) {
    pbl_mutex_unlock(&eng->lock);
    return EPD_FAST_SUBMIT_DISABLED;
  }

  const uint64_t now = pbl_uptime_ms();
  bool need_clean = !eng->plan.seeded || eng->clean_pending;
  bool erase_grey = false;
#ifdef CONFIG_READER_GREY
  struct epd_fast_plan *plan = &eng->plan;
  // Bound uninterrupted animation too. Normal bursts get one clean at rest.
  if (buf->continuous && eng->clean_after_scans &&
      eng->scans_since_clean >= 2U * eng->clean_after_scans) {
    need_clean = true;
  }
  if (plan->mem.pixels && plan->mem.mono_counts && eng->du_enabled) {
    const uint8_t pulses = buf->video ? plan->cfg.video_pulses : 1U;
    const bool change_drive = plan->scrolling != buf->scrolling ||
                              (plan->cfg.video_pulses && (plan->cfg.mono_white_pulses != pulses ||
                                                          plan->cfg.mono_black_pulses != pulses));
    if (!need_clean && buf->continuous && plan->mode == EPD_FAST_PLAN_GRAY_FULL &&
        !eng->du_pending) {
      if (plan->cfg.video_pulses) {
        plan->cfg.mono_white_pulses = plan->cfg.mono_black_pulses = pulses;
      }
      plan->scrolling = buf->scrolling;
      epd_fast_plan_begin_motion(plan);
      erase_grey = plan->pending != 0;
      eng->fast_dirty = true;
    } else if (plan->mode == EPD_FAST_PLAN_MONO_FULL && (!buf->continuous || change_drive)) {
      // A swipe can replace a watchface without an idle frame. Reset both
      // controller planes before switching between images and pulse masks.
      plan->mode = EPD_FAST_PLAN_GRAY_FULL;
      plan->scrolling = false;
      if (!need_clean) {
        eng->du_force_clear = true;
        eng->du_pending = true;
      }
    }
  }
#endif

  /* Optional watchface->UI exit scrub when configured by the backend. */
  if (!need_clean && eng->last_continuous && !buf->continuous && eng->clean_after_scans != 0U &&
      eng->scans_since_clean >= eng->clean_after_scans) {
    need_clean = true;
  }
  /* Optional periodic clean while animating continuously (skip quiet minute-tick updates). */
  if (!need_clean && eng->clean_interval_s != 0U &&
      (buf->continuous || eng->scans_since_clean >= 60U) && eng->scans_since_clean != 0U &&
      now - eng->last_clean_ms >= (uint64_t)eng->clean_interval_s * 1000ULL) {
    need_clean = true;
  }

  const bool du_ready = eng->du_enabled && eng->ops->du_refresh_start != nullptr &&
                        eng->ops->du_refresh_wait != nullptr;
  /*
   * Use single-shot balanced OTP DU (~220 ms, no B/W flash) for discrete UI / menus and the
   * initial frame of a watchface (!buf->continuous) so menus stay jet-black and every watchface
   * starts on a spotless slate before continuous fast scans begin.
   */
  const bool use_du = !need_clean && du_ready && (!buf->continuous || eng->du_pending);
  const bool force_du_clear = use_du && (eng->du_force_clear || eng->fast_dirty);

  eng->last_continuous = buf->continuous;
  eng->stats.frames++;

  bool should_wake = false;
  uint16_t fps = 0U;
  if (eng->fps_overlay) {
    const uint16_t live_fps = prv_fps_compute(eng, now);
#ifdef CONFIG_READER_GREY
    eng->fps_rotated = rotated;
    const bool settling = !buf->continuous || need_clean;
    const bool update = live_fps > 10U && now - eng->last_fps_hud_ms >= 500ULL;
#else
    const bool settling = false;
    const bool update = now - eng->last_fps_hud_ms >= 1500ULL;
#endif
    if (settling) {
      eng->shown_fps_tenths = 0U;
    } else if (eng->last_drawn_fps_tenths == UINT16_MAX ||
               (eng->shown_fps_tenths <= 10U && live_fps > 10U) || update) {
      eng->shown_fps_tenths = live_fps;
      eng->last_fps_hud_ms = now;
    }
    fps = eng->shown_fps_tenths;
  }
  if (need_clean) {
    /* Store full frame with badge composited inline so full_clean renders exact screen once. */
    (void)prv_ingest_buffer(eng, buf, 0U, (uint16_t)(eng->plan.height - 1U), rotated, true,
                            eng->fps_overlay, fps, nullptr, nullptr);
    eng->last_drawn_fps_tenths = eng->fps_overlay ? fps : UINT16_MAX;
    eng->clean_pending = true;
    eng->du_pending = false;
    eng->du_force_clear = false;
    should_wake = true;
  } else if (use_du) {
    const uint16_t in_y0 = force_du_clear ? 0U : y0;
    const uint16_t in_y1 = force_du_clear ? (uint16_t)(eng->plan.height - 1U) : y1;
    uint16_t start_y = 0U, end_y = 0U;
    uint32_t changed = prv_ingest_buffer(eng, buf, in_y0, in_y1, rotated, true, eng->fps_overlay,
                                         fps, &start_y, &end_y);
    if (changed != 0U || eng->du_force_clear || eng->du_pending ||
        (force_du_clear && eng->plan.mode != EPD_FAST_PLAN_GRAY_FULL)) {
      if (eng->fps_overlay) {
        if (fps != eng->last_drawn_fps_tenths) {
          changed += prv_stamp_fps_badge_uncovered(eng, fps, rotated, true, start_y, end_y);
        }
        eng->last_drawn_fps_tenths = fps;
      }
      if (force_du_clear) {
        eng->du_force_clear = true;
      }
      eng->du_pending = true;
      should_wake = true;
    }
  } else {
    uint16_t start_y = 0U, end_y = 0U;
    uint32_t changed = prv_ingest_buffer(eng, buf, y0, y1, rotated, false, eng->fps_overlay, fps,
                                         &start_y, &end_y);
    if (changed != 0U || erase_grey) {
      eng->frame_dirty = true;
      if (eng->fps_overlay) {
        if (fps != eng->last_drawn_fps_tenths) {
          changed += prv_stamp_fps_badge_uncovered(eng, fps, rotated, false, start_y, end_y);
        }
        eng->last_drawn_fps_tenths = fps;
      }
      should_wake = true;
    }
  }
  const bool async = should_wake && (eng->ops->notify_complete != nullptr);
  if (async) {
    eng->submit_seq++;
    eng->complete_pending = true;
  }
  pbl_mutex_unlock(&eng->lock);
  if (should_wake) {
    pbl_sem_give(&eng->wake);
  }
  return async ? EPD_FAST_SUBMIT_ASYNC : EPD_FAST_SUBMIT_DONE;
}

void epd_fast_invalidate(struct epd_fast *eng) {
  if (!eng->ready) {
    return;
  }
  (void)pbl_mutex_lock(&eng->io_lock, PBL_FOREVER);
  prv_leave_fast_full_io(eng);
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  const uint32_t seq = eng->submit_seq;
  eng->plan.seeded = false;
  eng->plan.pending = 0U;
  eng->plan.hold_end_pending = false;
  eng->clean_pending = false;
  eng->du_pending = false;
  eng->du_force_clear = false;
  eng->fast_dirty = false;
  eng->frame_dirty = false;
  eng->last_drawn_fps_tenths = UINT16_MAX;
  eng->shown_fps_tenths = 0U;
  eng->last_fps_hud_ms = 0U;
  pbl_mutex_unlock(&eng->lock);
  pbl_mutex_unlock(&eng->io_lock);
  prv_notify_complete(eng, true, seq, 0);
}

void epd_fast_drain(struct epd_fast *eng, uint32_t timeout_ms) {
  if (!eng->ready) {
    return;
  }
  const uint64_t deadline = pbl_uptime_ms() + timeout_ms;
  for (;;) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    const bool busy =
        eng->in_flight || eng->scan_inflight ||
        (eng->enabled && (eng->clean_pending || eng->du_pending || epd_fast_plan_busy(&eng->plan)));
    pbl_mutex_unlock(&eng->lock);
    if (!busy || pbl_uptime_ms() >= deadline) {
      break;
    }
    pbl_sleep_ms(5U);
  }
}

void epd_fast_request_clean(struct epd_fast *eng) {
  if (!eng->ready) {
    return;
  }
  bool wake = false;
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (eng->enabled && eng->plan.seeded) {
    eng->clean_pending = true;
    wake = true;
  }
  pbl_mutex_unlock(&eng->lock);
  if (wake) {
    pbl_sem_give(&eng->wake);
  }
}

void epd_fast_hw_lock(struct epd_fast *eng) {
  if (!eng->ready) {
    return;
  }
  (void)pbl_mutex_lock(&eng->io_lock, PBL_FOREVER);
  (void)prv_finish_inflight_io(eng);
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
}

void epd_fast_hw_unlock(struct epd_fast *eng) {
  if (!eng->ready) {
    return;
  }
  pbl_mutex_unlock(&eng->lock);
  pbl_mutex_unlock(&eng->io_lock);
}

#ifdef CONFIG_SHELL
#include <pbl/shell/shell.h>

static const char *const s_mode_names[] = {
  [EPD_FAST_PLAN_GRAY_FULL] = "gray-full",
  [EPD_FAST_PLAN_GRAY_POOL] = "gray-pool",
  [EPD_FAST_PLAN_MONO_FULL] = "mono-full",
  [EPD_FAST_PLAN_MONO_TILED] = "mono-tiled",
};

static int prv_cmd_fast(const struct pbl_shell *sh, size_t argc, char **argv) {
  struct epd_fast *eng = s_active_engine;
  if (eng == nullptr || !eng->ready) {
    pbl_shell_error(sh, "epd_fast not initialized");
    return -ENOTSUP;
  }
  const bool is_fps_cmd = (argc == 3 && strcmp(argv[1], "fps") == 0);
  unsigned long val = 0;
  if (argc == 3 && !is_fps_cmd && pbl_shell_strtoul(argv[2], &val) != 0) {
    return -EINVAL;
  }

  const bool need_io = (argc == 2 && (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "off") == 0)) ||
                       (argc == 3 && (strcmp(argv[1], "fr") == 0 || strcmp(argv[1], "str") == 0 ||
                                      strcmp(argv[1], "hold") == 0 || strcmp(argv[1], "du") == 0));
  if (need_io) {
    (void)pbl_mutex_lock(&eng->io_lock, PBL_FOREVER);
  }
  int ret = 0;
  bool wake = false;
  if (argc == 2 && strcmp(argv[1], "on") == 0) {
    if (eng->ops->toggle_lock != nullptr) {
      eng->ops->toggle_lock(eng->ops_ctx, true);
    }
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->plan.seeded = false;
    eng->plan.pending = 0U;
    eng->plan.hold_end_pending = false;
    eng->clean_pending = false;
    eng->du_pending = false;
    eng->du_force_clear = false;
    eng->fast_dirty = false;
    eng->frame_dirty = false;
    eng->last_drawn_fps_tenths = UINT16_MAX;
    eng->enabled = true;
    pbl_mutex_unlock(&eng->lock);
    if (eng->ops->toggle_unlock != nullptr) {
      eng->ops->toggle_unlock(eng->ops_ctx);
    }
  } else if (argc == 2 && strcmp(argv[1], "off") == 0) {
    /* Leave fast mode while enabled is still true so stock fallback cannot race SPI. */
    prv_leave_fast_full_io(eng);
    if (eng->ops->toggle_lock != nullptr) {
      eng->ops->toggle_lock(eng->ops_ctx, false);
    }
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->enabled = false;
    eng->plan.seeded = false;
    eng->plan.pending = 0U;
    eng->plan.hold_end_pending = false;
    eng->clean_pending = false;
    eng->du_pending = false;
    eng->du_force_clear = false;
    eng->fast_dirty = false;
    eng->frame_dirty = false;
    eng->last_drawn_fps_tenths = UINT16_MAX;
    pbl_mutex_unlock(&eng->lock);
    if (eng->ops->toggle_unlock != nullptr) {
      eng->ops->toggle_unlock(eng->ops_ctx);
    }
  } else if (argc == 2 && strcmp(argv[1], "clean") == 0) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    if (eng->enabled && eng->plan.seeded) {
      eng->clean_pending = true;
      wake = true;
    } else {
      ret = -EAGAIN;
    }
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 2 && strcmp(argv[1], "reset") == 0) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->stats = (struct epd_fast_stats){0};
    eng->plan.stats = (struct epd_fast_plan_stats){0};
    eng->fps_ring_count = 0U;
    eng->fps_ring_head = 0U;
    eng->shown_fps_tenths = 0U;
    eng->last_fps_hud_ms = 0U;
    pbl_mutex_unlock(&eng->lock);
  } else if (is_fps_cmd && (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "off") == 0)) {
    const bool next_on = (strcmp(argv[2], "on") == 0);
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    const bool was_on = eng->fps_overlay;
    eng->fps_overlay = next_on;
    eng->last_drawn_fps_tenths = UINT16_MAX;
    if (was_on && !next_on) {
      /* Force next frame to scrub previously stamped badge pixels cleanly. */
      eng->plan.seeded = false;
      eng->plan.pending = 0U;
      eng->plan.hold_end_pending = false;
      eng->du_pending = false;
      eng->du_force_clear = false;
      eng->frame_dirty = false;
      wake = true;
    }
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "fr") == 0 && val <= 0xFFU) {
    prv_leave_fast_full_io(eng);
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->frame_rate = (uint8_t)val;
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "str") == 0 && val <= 0xFFU) {
    prv_leave_fast_full_io(eng);
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->strength = (uint8_t)val;
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "dose") == 0 && val >= 1U && val <= 15U) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    const uint8_t gray_d = (uint8_t)(val > EPD_FAST_DOSE_MAX ? EPD_FAST_DOSE_MAX : val);
    eng->plan.cfg.dose[0][3] = gray_d;
    eng->plan.cfg.dose[3][0] = gray_d;
    eng->plan.cfg.mono_black_pulses = (uint8_t)val;
    eng->plan.cfg.mono_white_pulses = (uint8_t)val;
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "period") == 0 && val <= 500U) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->min_pair_period_ms = (uint16_t)val;
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "hold") == 0 && val <= 1U) {
    (void)prv_finish_inflight_io(eng);
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->plan.cfg.pair_hold = (val != 0U);
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "du") == 0 && val <= 1U) {
    prv_leave_fast_full_io(eng);
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->du_enabled = (val != 0U) && eng->ops->du_refresh_start != nullptr &&
                      eng->ops->du_refresh_wait != nullptr;
    if (eng->du_pending) {
      eng->plan.seeded = false;
    }
    eng->du_pending = false;
    eng->du_force_clear = false;
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "clean_s") == 0 && val <= 86400U) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->clean_interval_s = (uint32_t)val;
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "clean_scans") == 0 && val <= 10000U) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->idle_clean_scans = (uint16_t)val;
    wake = (val != 0U);
    pbl_mutex_unlock(&eng->lock);
  } else if (argc != 1) {
    ret = -EINVAL;
  }

  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  struct epd_fast_stats st = eng->stats;
  st.fps_tenths = prv_fps_compute(eng, pbl_uptime_ms());
  const struct epd_fast_plan_stats pst = eng->plan.stats;
  const enum epd_fast_plan_mode mode = eng->plan.mode;
  const uint8_t fr = eng->frame_rate;
  const uint8_t strength = eng->strength;
  const uint8_t bw_dose = (mode == EPD_FAST_PLAN_MONO_FULL || mode == EPD_FAST_PLAN_MONO_TILED)
                              ? eng->plan.cfg.mono_black_pulses
                              : eng->plan.cfg.dose[3][0];
  const uint16_t period = eng->min_pair_period_ms;
  const uint16_t idle_clean = eng->idle_clean_scans;
  const unsigned since_clean = eng->scans_since_clean;
  const unsigned exit_clean = eng->clean_after_scans;
  const bool pair_hold = eng->plan.cfg.pair_hold;
  const bool enabled = eng->enabled;
  const bool seeded = eng->plan.seeded;
  const bool in_fast = eng->in_fast;
  const bool du_powered = eng->du_powered;
  const bool du_on = eng->du_enabled;
  const bool analog_on = eng->analog_on;
  const bool fps_overlay = eng->fps_overlay;
  const uint8_t slots = eng->plan.pool_slots;
  const uint32_t snap_seq = eng->submit_seq;
  pbl_mutex_unlock(&eng->lock);
  if (need_io) {
    pbl_mutex_unlock(&eng->io_lock);
  }
  if (!enabled) {
    prv_notify_complete(eng, true, snap_seq, 0);
  }

  if (wake) {
    pbl_sem_give(&eng->wake);
  }

  if (ret != 0) {
    pbl_shell_error(sh,
                    "epdfast [on|off|clean|reset|fps on|off|fr <code|hex>|str <N>|dose <N>|"
                    "du <0|1>|period <ms>|hold <0|1>|clean_s <sec>|clean_scans <N>]");
    return ret;
  }
  const uint32_t total_scans = st.scans + st.du_scans;
  pbl_shell_print(
      sh,
      "%s fast %s (%s%s%s): fr=0x%02x str=%u dose=%u du=%s pair_hold=%u period=%u ms "
      "idle_clean=%u fps_hud=%s",
      eng->name, enabled ? "on" : "off", s_mode_names[mode], seeded ? "" : " unseeded",
      (in_fast && analog_on) ? " active" : (du_powered ? " du" : (in_fast ? " standby" : " idle")),
      fr, (unsigned)strength, (unsigned)bw_dose, du_on ? "on" : "off", pair_hold ? 1U : 0U, period,
      (unsigned)idle_clean, fps_overlay ? "on" : "off");
  pbl_shell_print(sh,
                  "fps: %u.%u (peak %u.%u), frames=%u delivered=%u scans=%u du=%u pairs=%u "
                  "cleans=%u err=%u",
                  st.fps_tenths / 10U, st.fps_tenths % 10U, st.peak_fps_tenths / 10U,
                  st.peak_fps_tenths % 10U, (unsigned)st.frames, (unsigned)st.delivered_frames,
                  (unsigned)st.scans, (unsigned)st.du_scans, (unsigned)st.pair_scans,
                  (unsigned)st.cleans, (unsigned)st.failures);
  pbl_shell_print(
      sh,
      "avg scan: %u ms (upload %u ms [prep %u commit %u spi %u], busy %u ms, y=%u..%u), "
      "retargets=%u",
      total_scans ? (unsigned)(st.total_ms / total_scans) : 0U,
      total_scans ? (unsigned)(st.upload_ms / total_scans) : 0U,
      st.scans ? (unsigned)(st.prep_ms / st.scans) : 0U,
      st.scans ? (unsigned)(st.commit_ms / st.scans) : 0U,
      st.scans ? (unsigned)(st.spi_ms / st.scans) : 0U,
      total_scans ? (unsigned)(st.busy_ms / total_scans) : 0U, (unsigned)st.last_u0,
      (unsigned)st.last_u1, (unsigned)pst.retargets);
  if (mode == EPD_FAST_PLAN_GRAY_POOL) {
    pbl_shell_print(sh, "pool: peak %u/%u slots, spills=%u", (unsigned)pst.peak_pool_used,
                    (unsigned)slots, (unsigned)pst.pool_spills);
  } else if (mode == EPD_FAST_PLAN_GRAY_FULL) {
    pbl_shell_print(sh, "history: returns=%u reversals=%u", (unsigned)pst.history_returns,
                    (unsigned)pst.history_reversals);
  }
  pbl_shell_print(sh, "since_clean=%u exit_clean=%u", since_clean, exit_clean);
  return 0;
}

PBL_SHELL_CMD_ARG_REGISTER(
    epdfast, nullptr,
    "Fast e-ink [on|off|clean|reset|fps on|off|fr N|period MS|hold 0|1|clean_s S|clean_scans N]",
    prv_cmd_fast, 1, 2);
#endif
