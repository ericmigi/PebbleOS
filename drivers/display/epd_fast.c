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
                                              bool rotated, uint16_t skip_y0, uint16_t skip_y1) {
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
      memcpy(row_1bpp, eng->plan.mem.target + (uint32_t)py * row_bytes, row_bytes);
      prv_badge_overlay_row_1bpp(row_1bpp, w, h, py, rotated, &g, fps_tenths);
      changed += epd_fast_plan_submit_row_1bpp(&eng->plan, py, row_1bpp);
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
    memcpy(row_2bpp, eng->plan.mem.target + (uint32_t)py * row_stride, row_stride);
    prv_badge_overlay_row_2bpp(row_2bpp, w, h, py, rotated, &g, fps_tenths);
    changed += epd_fast_plan_submit_row_2bpp(&eng->plan, py, row_2bpp);
  }
  return changed;
}

static void prv_pack_mono_row_msb(const uint8_t *src_lsb, uint16_t width, bool flip_x,
                                  uint8_t *dst_msb) {
  const uint16_t row_bytes = (uint16_t)(width / 8U);
  if (!flip_x) {
    for (uint16_t bx = 0; bx < row_bytes; ++bx) {
      /* Pebble MONO is LSB-left; controller planes are MSB-left. */
      uint8_t v = src_lsb[bx];
      v = (uint8_t)(((v & 0xF0U) >> 4) | ((v & 0x0FU) << 4));
      v = (uint8_t)(((v & 0xCCU) >> 2) | ((v & 0x33U) << 2));
      v = (uint8_t)(((v & 0xAAU) >> 1) | ((v & 0x55U) << 1));
      dst_msb[bx] = v;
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
            epd_fast_plan_store_row_1bpp(&eng->plan, y, row_1bpp);
          } else {
            changed += epd_fast_plan_submit_row_1bpp(&eng->plan, y, row_1bpp);
          }
        } else if (store_only) {
          epd_fast_plan_store_row_argb2222(&eng->plan, y, row, rotated);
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
          epd_fast_plan_store_row_2bpp(&eng->plan, y, row_2bpp);
        } else {
          changed += epd_fast_plan_submit_row_2bpp(&eng->plan, y, row_2bpp);
        }
      } else if (store_only) {
        epd_fast_plan_store_row_argb2222(&eng->plan, y, row, rotated);
      } else {
        changed += epd_fast_plan_submit_row_argb2222(&eng->plan, y, row, rotated);
      }
    }
    return changed;
  }

  /* PBL_DISPLAY_FORMAT_MONO (with optional 4-level text detail overlay in 4-shade modes). */
  uint8_t msb_row[128];
  uint8_t detail_row[256];
  uint8_t row_2bpp[256];
  const bool use_detail =
      (buf->detail != nullptr) && buf->detail->grey &&
      (eng->plan.mode != EPD_FAST_PLAN_MONO_FULL && eng->plan.mode != EPD_FAST_PLAN_MONO_TILED) &&
      ((uint32_t)w / 4U <= sizeof(detail_row));

  for (uint16_t y = start_y; y <= end_y; ++y) {
    const uint16_t sy = rotated ? (uint16_t)(h - 1U - y) : y;
    const uint8_t *src = buf->data + (uint32_t)sy * buf->pitch;
    prv_pack_mono_row_msb(src, w, rotated, msb_row);

    if (use_detail && buf->detail->row(buf->detail, sy, detail_row)) {
      /*
       * Combine 1-bit frame with 2bpp detail (0=use mono, 1=light grey -> shade 2,
       * 2=dark grey -> shade 1, 3=black -> shade 0).
       */
      const uint16_t row_stride = (uint16_t)(w / 4U);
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
      if (g.valid) {
        prv_badge_overlay_row_2bpp(row_2bpp, w, h, y, rotated, &g, fps_tenths);
      }
      if (store_only) {
        epd_fast_plan_store_row_2bpp(&eng->plan, y, row_2bpp);
      } else {
        changed += epd_fast_plan_submit_row_2bpp(&eng->plan, y, row_2bpp);
      }
    } else {
      if (g.valid) {
        prv_badge_overlay_row_1bpp(msb_row, w, h, y, rotated, &g, fps_tenths);
      }
      if (store_only) {
        epd_fast_plan_store_row_1bpp(&eng->plan, y, msb_row);
      } else {
        changed += epd_fast_plan_submit_row_1bpp(&eng->plan, y, msb_row);
      }
    }
  }
  return changed;
}

/* Caller holds io_lock (lock NOT held on entry or exit). */
static void prv_leave_fast_full_io(struct epd_fast *eng) {
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  const bool in_fast = eng->in_fast;
  const bool analog_on = eng->analog_on;
  pbl_mutex_unlock(&eng->lock);
  if (!in_fast) {
    return;
  }
  if (analog_on && eng->ops->analog_power != nullptr) {
    (void)eng->ops->analog_power(eng->ops_ctx, false);
  }
  if (eng->ops->leave_fast != nullptr) {
    (void)eng->ops->leave_fast(eng->ops_ctx);
  }
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  eng->analog_on = false;
  eng->in_fast = false;
  eng->ram_known = false;
  pbl_mutex_unlock(&eng->lock);
}

/*
 * Idle power-down after idle_off_ms: when the controller supports analog_power() (SSD1681,
 * SSD1677), drop analog boost rails while keeping the volatile LUT and RAM planes warm so the
 * next button press wakes in ~15 ms without a hardware reset. Controllers without separate
 * analog_power (UC8279, UC8253) leave fast mode via POF.
 */
static void prv_idle_power_off_io(struct epd_fast *eng) {
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  const bool in_fast = eng->in_fast;
  const bool analog_on = eng->analog_on;
  pbl_mutex_unlock(&eng->lock);
  if (!in_fast) {
    return;
  }
  if (eng->ops->analog_power != nullptr) {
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

/* Caller holds io_lock; lock is acquired briefly around plan upload & seed, then released for wait.
 */
static int prv_do_clean(struct epd_fast *eng) {
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled || !eng->clean_pending) {
    eng->clean_pending = false;
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }
  const bool was_in_fast = eng->in_fast;
  pbl_mutex_unlock(&eng->lock);

  if (was_in_fast) {
    prv_leave_fast_full_io(eng);
  }

  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled || !eng->clean_pending) {
    eng->clean_pending = false;
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }
  int ret = eng->ops->full_clean_start(eng->ops_ctx, &eng->plan);
  eng->ram_known = false;
  eng->clean_pending = false;
  if (ret == 0) {
    /*
     * Seed optical state from the exact binary frame now refreshing and reset clean counters
     * before releasing lock, so submits arriving during the 1.4-2.0 s BUSY wait never block
     * KernelMain, diff cleanly, and cannot re-arm a duplicate periodic clean.
     */
    epd_fast_plan_seed_from_target(&eng->plan);
    eng->frame_dirty = false;
    eng->scans_since_clean = 0U;
    eng->last_clean_ms = pbl_uptime_ms();
  } else {
    eng->stats.failures++;
    eng->plan.seeded = false;
    PBL_LOG_ERR("%s full clean start failed (%d)", eng->name, ret);
  }
  pbl_mutex_unlock(&eng->lock);

  if (ret != 0) {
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
  } else {
    eng->stats.failures++;
    eng->plan.seeded = false;
    PBL_LOG_ERR("%s full clean wait failed (%d)", eng->name, ret);
  }
  pbl_mutex_unlock(&eng->lock);
  return ret;
}

/* Caller holds io_lock (lock NOT held on entry or exit). */
static int prv_step_once(struct epd_fast *eng) {
  const uint16_t h = eng->plan.height;

  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled || !eng->plan.seeded || eng->clean_pending ||
      (eng->plan.pending == 0U && !eng->plan.hold_end_pending)) {
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }

  /* Enforce minimum drive-pair period (default 30 ms = 33.3 FPS safety floor). */
  uint32_t wait_ms = 0U;
  if (eng->last_scan_start_ms != 0U && eng->min_pair_period_ms != 0U) {
    const uint64_t now = pbl_uptime_ms();
    const uint64_t elapsed = now - eng->last_scan_start_ms;
    if (elapsed < eng->min_pair_period_ms) {
      wait_ms = (uint32_t)(eng->min_pair_period_ms - elapsed);
    }
  }
  const uint8_t fr = eng->frame_rate;
  const uint8_t strength = eng->strength;
  const bool in_fast = eng->in_fast;
  const bool analog_on = eng->analog_on;
  pbl_mutex_unlock(&eng->lock);

  if (wait_ms != 0U) {
    pbl_sleep_ms(wait_ms);
  }

  int ret = 0;
  bool entered_fast = false;
  bool powered_analog = false;
  if (!in_fast) {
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
    eng->analog_on = true;
    eng->ram_known = false;
  } else if (powered_analog) {
    eng->analog_on = true;
  }
  if (!eng->enabled || !eng->plan.seeded || eng->clean_pending) {
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }
  uint16_t used_first = h, used_last = 0U;
  const uint32_t cur_driven = epd_fast_plan_scan_bounds(&eng->plan, false, &used_first, &used_last);
  if (cur_driven == 0U && !eng->plan.hold_end_pending) {
    pbl_mutex_unlock(&eng->lock);
    return 0;
  }

  const bool carried_frame = eng->frame_dirty;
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

  const uint64_t up0 = pbl_uptime_ms();
  if (cur_driven != 0U || !eng->ram_known || eng->ram_first <= eng->ram_last) {
    ret = eng->ops->upload_masks(eng->ops_ctx, &eng->plan, u0, u1, false);
    if (ret != 0) {
      pbl_mutex_unlock(&eng->lock);
      goto fail;
    }
  }
  const uint64_t up1 = pbl_uptime_ms();
  eng->ram_known = !eng->ram_volatile;
  eng->ram_first = cur_driven != 0U ? used_first : h;
  eng->ram_last = cur_driven != 0U ? used_last : 0U;

  const bool do_pair = eng->plan.cfg.pair_hold && cur_driven != 0U;
  if (!do_pair) {
    /*
     * Commit before releasing lock so submits arriving during BUSY diff against the post-scan
     * optical state and never block KernelMain.
     */
    epd_fast_plan_commit(&eng->plan, cur_driven != 0U, false);
    pbl_mutex_unlock(&eng->lock);
  }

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
  eng->stats.scans++;
  if (do_pair) {
    eng->stats.pair_scans++;
  }
  eng->scans_since_clean++;
  eng->stats.upload_ms += upload_ms;
  eng->stats.busy_ms += busy_ms;
  eng->stats.total_ms += (uint32_t)(scan_end - scan_start);
  if (carried_frame) {
    prv_fps_record(eng, scan_end);
  }
  pbl_mutex_unlock(&eng->lock);
  return 0;

fail:
  prv_leave_fast_full_io(eng);
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  eng->stats.failures++;
  eng->plan.seeded = false;
  eng->plan.pending = 0U;
  eng->plan.hold_end_pending = false;
  PBL_LOG_ERR("%s fast scan failed (%d)", eng->name, ret);
  pbl_mutex_unlock(&eng->lock);
  return ret;
}

static void prv_scan_thread(void *arg) {
  struct epd_fast *eng = arg;
  for (;;) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    const bool enabled = eng->enabled;
    const bool work = enabled && (eng->clean_pending || epd_fast_plan_busy(&eng->plan));
    const bool need_idle_timer =
        !work && eng->in_fast && (eng->ops->analog_power != nullptr ? eng->analog_on : true);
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

    (void)pbl_mutex_lock(&eng->io_lock, PBL_FOREVER);
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    bool do_clean = eng->enabled && eng->clean_pending;
    const bool do_step = !do_clean && eng->enabled && epd_fast_plan_busy(&eng->plan);
    const bool do_idle = !do_clean && !do_step && woken != 0 && need_idle_timer && eng->in_fast &&
                         (eng->ops->analog_power == nullptr || eng->analog_on);
    if (!do_clean && !do_step && !do_idle && woken != 0 && need_idle_clean && eng->enabled &&
        eng->plan.seeded && eng->idle_clean_scans != 0U &&
        eng->scans_since_clean >= eng->idle_clean_scans) {
      eng->clean_pending = true;
      do_clean = true;
    }
    if (do_clean || do_step) {
      eng->in_flight = true;
    }
    pbl_mutex_unlock(&eng->lock);

    if (do_clean) {
      (void)prv_do_clean(eng);
    } else if (do_step) {
      (void)prv_step_once(eng);
    } else if (do_idle) {
      prv_idle_power_off_io(eng);
      (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
      eng->stats.fps_tenths = prv_fps_compute(eng, pbl_uptime_ms());
      pbl_mutex_unlock(&eng->lock);
    }
    if (do_clean || do_step) {
      (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
      eng->in_flight = false;
      pbl_mutex_unlock(&eng->lock);
    }
    pbl_mutex_unlock(&eng->io_lock);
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
  eng->fps_overlay = false;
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

bool epd_fast_submit(struct epd_fast *eng, const struct pbl_display_buffer *buf, uint16_t y0,
                     uint16_t y1, bool rotated) {
  if (!eng->ready) {
    return false;
  }
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  if (!eng->enabled) {
    pbl_mutex_unlock(&eng->lock);
    return false;
  }

  const uint64_t now = pbl_uptime_ms();
  bool need_clean = !eng->plan.seeded || eng->clean_pending;

  /* Optional watchface->UI exit scrub when configured by the backend. */
  if (!need_clean && eng->last_continuous && !buf->continuous && eng->clean_after_scans != 0U &&
      eng->scans_since_clean >= eng->clean_after_scans) {
    need_clean = true;
  }
  /* Optional periodic clean while animating continuously. */
  if (!need_clean && eng->clean_interval_s != 0U && eng->scans_since_clean != 0U &&
      now - eng->last_clean_ms >= (uint64_t)eng->clean_interval_s * 1000ULL) {
    need_clean = true;
  }

  eng->last_continuous = buf->continuous;
  eng->stats.frames++;

  bool should_wake = false;
  const uint16_t fps = eng->fps_overlay ? prv_fps_compute(eng, now) : 0U;
  if (need_clean) {
    /* Store full frame with badge composited inline so full_clean renders exact screen once. */
    (void)prv_ingest_buffer(eng, buf, 0U, (uint16_t)(eng->plan.height - 1U), rotated, true,
                            eng->fps_overlay, fps, nullptr, nullptr);
    eng->last_drawn_fps_tenths = eng->fps_overlay ? fps : UINT16_MAX;
    eng->clean_pending = true;
    should_wake = true;
  } else {
    uint16_t start_y = 0U, end_y = 0U;
    uint32_t changed = prv_ingest_buffer(eng, buf, y0, y1, rotated, false, eng->fps_overlay, fps,
                                         &start_y, &end_y);
    if (changed != 0U) {
      eng->frame_dirty = true;
      if (eng->fps_overlay) {
        if (fps != eng->last_drawn_fps_tenths) {
          changed += prv_stamp_fps_badge_uncovered(eng, fps, rotated, start_y, end_y);
        }
        eng->last_drawn_fps_tenths = fps;
      }
      should_wake = true;
    }
  }
  pbl_mutex_unlock(&eng->lock);
  if (should_wake) {
    pbl_sem_give(&eng->wake);
  }
  return true;
}

void epd_fast_invalidate(struct epd_fast *eng) {
  if (!eng->ready) {
    return;
  }
  (void)pbl_mutex_lock(&eng->io_lock, PBL_FOREVER);
  prv_leave_fast_full_io(eng);
  (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
  eng->plan.seeded = false;
  eng->plan.pending = 0U;
  eng->plan.hold_end_pending = false;
  eng->clean_pending = false;
  eng->frame_dirty = false;
  eng->last_drawn_fps_tenths = UINT16_MAX;
  pbl_mutex_unlock(&eng->lock);
  pbl_mutex_unlock(&eng->io_lock);
}

void epd_fast_drain(struct epd_fast *eng, uint32_t timeout_ms) {
  if (!eng->ready) {
    return;
  }
  const uint64_t deadline = pbl_uptime_ms() + timeout_ms;
  for (;;) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    const bool busy =
        eng->in_flight || (eng->enabled && (eng->clean_pending || epd_fast_plan_busy(&eng->plan)));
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
                       (argc == 3 && strcmp(argv[1], "fr") == 0);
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
    }
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "fr") == 0 && val <= 0xFFU) {
    prv_leave_fast_full_io(eng);
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->frame_rate = (uint8_t)val;
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "period") == 0 && val <= 500U) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->min_pair_period_ms = (uint16_t)val;
    pbl_mutex_unlock(&eng->lock);
  } else if (argc == 3 && strcmp(argv[1], "hold") == 0 && val <= 1U) {
    (void)pbl_mutex_lock(&eng->lock, PBL_FOREVER);
    eng->plan.cfg.pair_hold = (val != 0U);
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
  const uint16_t period = eng->min_pair_period_ms;
  const uint16_t idle_clean = eng->idle_clean_scans;
  const bool pair_hold = eng->plan.cfg.pair_hold;
  const bool enabled = eng->enabled;
  const bool seeded = eng->plan.seeded;
  const bool in_fast = eng->in_fast;
  const bool analog_on = eng->analog_on;
  const bool fps_overlay = eng->fps_overlay;
  const uint8_t slots = eng->plan.pool_slots;
  pbl_mutex_unlock(&eng->lock);
  if (need_io) {
    pbl_mutex_unlock(&eng->io_lock);
  }

  if (wake) {
    pbl_sem_give(&eng->wake);
  }

  if (ret != 0) {
    pbl_shell_error(sh,
                    "epdfast [on|off|clean|reset|fps on|off|fr <code|hex>|period <ms>|"
                    "hold <0|1>|clean_s <sec>|clean_scans <N>]");
    return ret;
  }
  pbl_shell_print(
      sh, "%s fast %s (%s%s%s): fr=0x%02x pair_hold=%u period=%u ms idle_clean=%u fps_hud=%s",
      eng->name, enabled ? "on" : "off", s_mode_names[mode], seeded ? "" : " unseeded",
      (in_fast && analog_on) ? " active" : (in_fast ? " standby" : " idle"), fr,
      pair_hold ? 1U : 0U, period, (unsigned)idle_clean, fps_overlay ? "on" : "off");
  pbl_shell_print(
      sh, "fps: %u.%u (peak %u.%u), frames=%u delivered=%u scans=%u pairs=%u cleans=%u err=%u",
      st.fps_tenths / 10U, st.fps_tenths % 10U, st.peak_fps_tenths / 10U, st.peak_fps_tenths % 10U,
      (unsigned)st.frames, (unsigned)st.delivered_frames, (unsigned)st.scans,
      (unsigned)st.pair_scans, (unsigned)st.cleans, (unsigned)st.failures);
  pbl_shell_print(sh, "avg scan: %u ms (upload %u ms, busy %u ms), retargets=%u",
                  st.scans ? (unsigned)(st.total_ms / st.scans) : 0U,
                  st.scans ? (unsigned)(st.upload_ms / st.scans) : 0U,
                  st.scans ? (unsigned)(st.busy_ms / st.scans) : 0U, (unsigned)pst.retargets);
  if (mode == EPD_FAST_PLAN_GRAY_POOL) {
    pbl_shell_print(sh, "pool: peak %u/%u slots, spills=%u", (unsigned)pst.peak_pool_used,
                    (unsigned)slots, (unsigned)pst.pool_spills);
  } else if (mode == EPD_FAST_PLAN_GRAY_FULL) {
    pbl_shell_print(sh, "history: returns=%u reversals=%u", (unsigned)pst.history_returns,
                    (unsigned)pst.history_reversals);
  }
  return 0;
}

PBL_SHELL_CMD_ARG_REGISTER(
    epdfast, nullptr,
    "Fast e-ink [on|off|clean|reset|fps on|off|fr N|period MS|hold 0|1|clean_s S|clean_scans N]",
    prv_cmd_fast, 1, 2);
#endif
