/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "epd_fast_plan.h"

#include <string.h>

#define POOL_REFINE_TAG 0xE0U
#define POOL_SPILL_TAG  0xF0U

#if defined(__GNUC__) || defined(__clang__)
#define EPD_ALWAYS_INLINE static inline __attribute__((always_inline))
#else
#define EPD_ALWAYS_INLINE static inline
#endif

/*
 * Fast 2bpp (4 pixels/byte) -> 4-bit MSB-first mask table (stored in .rodata, 0 B RAM):
 *   high nibble [7:4]: 1 where shade >= 2 (L or W; used for binary export and rem > 3 spill)
 *   low  nibble [3:0]: 1 where shade == 3 (W only; invert input byte ~v for shade == 0 K only)
 */
static const uint8_t s_spill_lut[256] = {
  0x00U, 0x00U, 0x80U, 0x88U, 0x00U, 0x00U, 0x80U, 0x88U, 0x40U, 0x40U, 0xC0U, 0xC8U, 0x44U, 0x44U,
  0xC4U, 0xCCU, 0x00U, 0x00U, 0x80U, 0x88U, 0x00U, 0x00U, 0x80U, 0x88U, 0x40U, 0x40U, 0xC0U, 0xC8U,
  0x44U, 0x44U, 0xC4U, 0xCCU, 0x20U, 0x20U, 0xA0U, 0xA8U, 0x20U, 0x20U, 0xA0U, 0xA8U, 0x60U, 0x60U,
  0xE0U, 0xE8U, 0x64U, 0x64U, 0xE4U, 0xECU, 0x22U, 0x22U, 0xA2U, 0xAAU, 0x22U, 0x22U, 0xA2U, 0xAAU,
  0x62U, 0x62U, 0xE2U, 0xEAU, 0x66U, 0x66U, 0xE6U, 0xEEU, 0x00U, 0x00U, 0x80U, 0x88U, 0x00U, 0x00U,
  0x80U, 0x88U, 0x40U, 0x40U, 0xC0U, 0xC8U, 0x44U, 0x44U, 0xC4U, 0xCCU, 0x00U, 0x00U, 0x80U, 0x88U,
  0x00U, 0x00U, 0x80U, 0x88U, 0x40U, 0x40U, 0xC0U, 0xC8U, 0x44U, 0x44U, 0xC4U, 0xCCU, 0x20U, 0x20U,
  0xA0U, 0xA8U, 0x20U, 0x20U, 0xA0U, 0xA8U, 0x60U, 0x60U, 0xE0U, 0xE8U, 0x64U, 0x64U, 0xE4U, 0xECU,
  0x22U, 0x22U, 0xA2U, 0xAAU, 0x22U, 0x22U, 0xA2U, 0xAAU, 0x62U, 0x62U, 0xE2U, 0xEAU, 0x66U, 0x66U,
  0xE6U, 0xEEU, 0x10U, 0x10U, 0x90U, 0x98U, 0x10U, 0x10U, 0x90U, 0x98U, 0x50U, 0x50U, 0xD0U, 0xD8U,
  0x54U, 0x54U, 0xD4U, 0xDCU, 0x10U, 0x10U, 0x90U, 0x98U, 0x10U, 0x10U, 0x90U, 0x98U, 0x50U, 0x50U,
  0xD0U, 0xD8U, 0x54U, 0x54U, 0xD4U, 0xDCU, 0x30U, 0x30U, 0xB0U, 0xB8U, 0x30U, 0x30U, 0xB0U, 0xB8U,
  0x70U, 0x70U, 0xF0U, 0xF8U, 0x74U, 0x74U, 0xF4U, 0xFCU, 0x32U, 0x32U, 0xB2U, 0xBAU, 0x32U, 0x32U,
  0xB2U, 0xBAU, 0x72U, 0x72U, 0xF2U, 0xFAU, 0x76U, 0x76U, 0xF6U, 0xFEU, 0x11U, 0x11U, 0x91U, 0x99U,
  0x11U, 0x11U, 0x91U, 0x99U, 0x51U, 0x51U, 0xD1U, 0xD9U, 0x55U, 0x55U, 0xD5U, 0xDDU, 0x11U, 0x11U,
  0x91U, 0x99U, 0x11U, 0x11U, 0x91U, 0x99U, 0x51U, 0x51U, 0xD1U, 0xD9U, 0x55U, 0x55U, 0xD5U, 0xDDU,
  0x31U, 0x31U, 0xB1U, 0xB9U, 0x31U, 0x31U, 0xB1U, 0xB9U, 0x71U, 0x71U, 0xF1U, 0xF9U, 0x75U, 0x75U,
  0xF5U, 0xFDU, 0x33U, 0x33U, 0xB3U, 0xBBU, 0x33U, 0x33U, 0xB3U, 0xBBU, 0x73U, 0x73U, 0xF3U, 0xFBU,
  0x77U, 0x77U, 0xF7U, 0xFFU,
};

/* 4 MSB-first 1bpp pixels -> 1 byte of 2bpp K(00)/W(11) shades (16 B .rodata). */
static const uint8_t s_nibble_to_2bpp[16] = {
  0x00U, 0xC0U, 0x30U, 0xF0U, 0x0CU, 0xCCU, 0x3CU, 0xFCU,
  0x03U, 0xC3U, 0x33U, 0xF3U, 0x0FU, 0xCFU, 0x3FU, 0xFFU,
};

/* Precomputed ARGB2222 RGB6 -> 4-shade optical level table (matches epd_fast_argb2222_to_shade). */
static const uint8_t s_rgb64_shade[64] = {
  0U, 0U, 0U, 0U, 1U, 1U, 1U, 1U, 1U, 2U, 2U, 2U, 2U, 2U, 2U, 2U, 0U, 0U, 0U, 0U, 1U, 1U,
  1U, 1U, 2U, 2U, 2U, 2U, 2U, 2U, 3U, 3U, 0U, 0U, 1U, 1U, 1U, 1U, 1U, 1U, 2U, 2U, 2U, 2U,
  3U, 3U, 3U, 3U, 1U, 1U, 1U, 1U, 1U, 1U, 1U, 2U, 2U, 2U, 2U, 2U, 3U, 3U, 3U, 3U,
};

/* Precomputed ARGB2222 RGB6 -> 4x4 Bayer threshold (0..16, exact match for luma*16 > bayer*768). */
static const uint8_t s_rgb64_bayer[64] = {
  0U, 1U, 1U, 2U, 4U, 5U, 5U, 5U, 8U,  9U,  9U,  9U,  12U, 12U, 13U, 13U,
  2U, 2U, 2U, 3U, 5U, 6U, 6U, 7U, 9U,  10U, 10U, 10U, 13U, 13U, 14U, 14U,
  3U, 3U, 4U, 4U, 7U, 7U, 7U, 8U, 10U, 11U, 11U, 12U, 14U, 15U, 15U, 15U,
  4U, 4U, 5U, 5U, 8U, 8U, 8U, 9U, 11U, 12U, 12U, 13U, 15U, 16U, 16U, 16U,
};

void epd_fast_plan_argb2222_row_to_1bpp(const uint8_t *argb_row, uint16_t width, uint16_t y,
                                        bool flip_x, uint8_t *out_1bpp) {
  static const uint8_t bayer[4][4] = {
    {0U, 8U, 2U, 10U},
    {12U, 4U, 14U, 6U},
    {3U, 11U, 1U, 9U},
    {15U, 7U, 13U, 5U},
  };
  const uint8_t *brow = bayer[y & 3U];
  const uint16_t row_bytes = (uint16_t)(width / 8U);
  if (!flip_x) {
    for (uint16_t bx = 0; bx < row_bytes; ++bx) {
      const uint8_t *q = argb_row + (uint32_t)bx * 8U;
      uint32_t w0, w1;
      memcpy(&w0, q, sizeof(w0));
      memcpy(&w1, q + 4U, sizeof(w1));
      if (w0 == 0xFFFFFFFFU && w1 == 0xFFFFFFFFU) {
        out_1bpp[bx] = 0xFFU;
      } else if (w0 == 0xC0C0C0C0U && w1 == 0xC0C0C0C0U) {
        out_1bpp[bx] = 0x00U;
      } else {
        uint8_t packed = 0U;
        if (brow[0] < s_rgb64_bayer[q[0] & 0x3FU]) {
          packed |= 0x80U;
        }
        if (brow[1] < s_rgb64_bayer[q[1] & 0x3FU]) {
          packed |= 0x40U;
        }
        if (brow[2] < s_rgb64_bayer[q[2] & 0x3FU]) {
          packed |= 0x20U;
        }
        if (brow[3] < s_rgb64_bayer[q[3] & 0x3FU]) {
          packed |= 0x10U;
        }
        if (brow[0] < s_rgb64_bayer[q[4] & 0x3FU]) {
          packed |= 0x08U;
        }
        if (brow[1] < s_rgb64_bayer[q[5] & 0x3FU]) {
          packed |= 0x04U;
        }
        if (brow[2] < s_rgb64_bayer[q[6] & 0x3FU]) {
          packed |= 0x02U;
        }
        if (brow[3] < s_rgb64_bayer[q[7] & 0x3FU]) {
          packed |= 0x01U;
        }
        out_1bpp[bx] = packed;
      }
    }
  } else {
    for (uint16_t bx = 0; bx < row_bytes; ++bx) {
      const uint16_t rx = (uint16_t)(width - 1U - (uint32_t)bx * 8U);
      uint8_t packed = 0U;
      if (brow[0] < s_rgb64_bayer[argb_row[rx] & 0x3FU]) {
        packed |= 0x80U;
      }
      if (brow[1] < s_rgb64_bayer[argb_row[rx - 1U] & 0x3FU]) {
        packed |= 0x40U;
      }
      if (brow[2] < s_rgb64_bayer[argb_row[rx - 2U] & 0x3FU]) {
        packed |= 0x20U;
      }
      if (brow[3] < s_rgb64_bayer[argb_row[rx - 3U] & 0x3FU]) {
        packed |= 0x10U;
      }
      if (brow[0] < s_rgb64_bayer[argb_row[rx - 4U] & 0x3FU]) {
        packed |= 0x08U;
      }
      if (brow[1] < s_rgb64_bayer[argb_row[rx - 5U] & 0x3FU]) {
        packed |= 0x04U;
      }
      if (brow[2] < s_rgb64_bayer[argb_row[rx - 6U] & 0x3FU]) {
        packed |= 0x02U;
      }
      if (brow[3] < s_rgb64_bayer[argb_row[rx - 7U] & 0x3FU]) {
        packed |= 0x01U;
      }
      out_1bpp[bx] = packed;
    }
  }
}

static uint8_t prv_clamp_u8(int val, unsigned lo, unsigned hi) {
  if (val < (int)lo) {
    return (uint8_t)lo;
  }
  if (val > (int)hi) {
    return (uint8_t)hi;
  }
  return (uint8_t)val;
}

bool epd_fast_gray_config_valid(const struct epd_fast_gray_config *cfg) {
  if (cfg == nullptr) {
    return false;
  }
  if ((cfg->hold_mask & EPD_FAST_HOLD_DIAG) != EPD_FAST_HOLD_DIAG) {
    return false;
  }
  if (cfg->retarget_percent < 50U || cfg->retarget_percent > 200U || cfg->history_mode > 3U) {
    return false;
  }
  if (cfg->mono_black_pulses == 0U || cfg->mono_black_pulses > 15U ||
      cfg->mono_white_pulses == 0U || cfg->mono_white_pulses > 15U || cfg->video_pulses > 15U) {
    return false;
  }
  for (unsigned a = 0; a < 4U; ++a) {
    for (unsigned b = 0; b < 4U; ++b) {
      const uint8_t d = cfg->dose[a][b];
      if (a == b ? d != 0U : (d == 0U || d > EPD_FAST_DOSE_MAX)) {
        return false;
      }
    }
  }
  return true;
}

bool epd_fast_plan_init(struct epd_fast_plan *p, enum epd_fast_plan_mode mode, uint16_t width,
                        uint16_t height, uint8_t pool_slots, const struct epd_fast_gray_config *cfg,
                        const struct epd_fast_plan_buffers *mem) {
  if (p == nullptr || mem == nullptr || width == 0U || height == 0U || (width & 7U) != 0U) {
    return false;
  }
  const struct epd_fast_gray_config def = EPD_FAST_GRAY_CONFIG_DEFAULT;
  const struct epd_fast_gray_config *use_cfg = cfg ? cfg : &def;
  if (!epd_fast_gray_config_valid(use_cfg)) {
    return false;
  }

  if (mode == EPD_FAST_PLAN_GRAY_FULL) {
    if (mem->target == nullptr || mem->pixels == nullptr || mem->active == nullptr) {
      return false;
    }
  } else if (mode == EPD_FAST_PLAN_GRAY_POOL) {
    if (pool_slots == 0U || pool_slots > EPD_FAST_POOL_MAX || mem->target == nullptr ||
        mem->pixels == nullptr || mem->tile_map == nullptr || mem->pool_free == nullptr) {
      return false;
    }
  } else if (mode == EPD_FAST_PLAN_MONO_FULL) {
    if (mem->target == nullptr || mem->mono_counts == nullptr) {
      return false;
    }
  } else if (mode == EPD_FAST_PLAN_MONO_TILED) {
    if (mem->target == nullptr || mem->active == nullptr || mem->tile_map == nullptr) {
      return false;
    }
  } else {
    return false;
  }

  memset(p, 0, sizeof(*p));
  p->mode = mode;
  p->width = width;
  p->height = height;
  p->row_bytes = (uint16_t)(width / 8U);
  p->tile_w = (uint16_t)EPD_FAST_POOL_TILE_COLS(width);
  p->tile_h = (uint16_t)EPD_FAST_POOL_TILE_ROWS(height);
  p->tiles = (uint32_t)p->tile_w * p->tile_h;
  p->pool_slots = pool_slots;
  p->mono_y0 = height;
  p->mono_y1 = 0U;
  p->cfg = *use_cfg;
  p->mem = *mem;
  return true;
}

/* ============================================================================
 * Shared InkBoy optical retarget & step math (used by GRAY_FULL and GRAY_POOL)
 * ============================================================================ */

static void prv_retarget(struct epd_fast_plan *p, epd_fast_pixel_t *pix, epd_fast_history_t *h,
                         uint8_t target) {
  const struct epd_fast_gray_config *cfg = &p->cfg;
  const unsigned level = pix->level;
  const unsigned low = level / 64U;
  const unsigned frac = level % 64U;
  const unsigned high = low < 3U ? low + 1U : low;
  const unsigned base =
      (cfg->dose[low][target] * (64U - frac) + cfg->dose[high][target] * frac + 63U) / 64U;
  unsigned budget = base;
  if (pix->remaining != 0U && base != 0U) {
    budget =
        prv_clamp_u8((int)((base * cfg->retarget_percent + 50U) / 100U), 1U, EPD_FAST_DOSE_MAX);
  }

  if (h != nullptr && cfg->history_mode != 0U) {
    const bool tracked = (pix->target == 0U || pix->target == 3U);
    const bool want_dark = (pix->target == 0U);
    const unsigned steps =
        (tracked && h->steps != 0U && h->darken == (uint8_t)want_dark) ? h->steps : 0U;
    /* Default InkBoy adaptive route: L(2) -> K(0) -> L(2). */
    const bool lkl = (steps != 0U && h->origin == 2U && pix->target == 0U && target == 2U);
    if (lkl) {
      if (pix->remaining == 0U && (cfg->history_mode & 1U) != 0U && level == 0U &&
          steps == cfg->dose[2][0]) {
        budget = prv_clamp_u8((int)base - 1, 1U, EPD_FAST_DOSE_MAX);
        p->stats.history_returns++;
      } else if (pix->remaining != 0U && base != 0U && (cfg->history_mode & 2U) != 0U) {
        budget = prv_clamp_u8((int)((base * 150U + 50U) / 100U), 1U, EPD_FAST_DOSE_MAX);
        p->stats.history_reversals++;
      }
    }
    const bool record_origin =
        (target == 0U || target == 3U) && pix->remaining == 0U && (level % 64U) == 0U;
    *h = (epd_fast_history_t){.origin = (uint8_t)(record_origin ? level / 64U : 4U)};
  }

  pix->source = (uint8_t)((level + 32U) / 64U);
  pix->remaining = (uint8_t)(budget & 0x0FU);
  pix->target = (uint8_t)(target & 3U);
  p->stats.retargets++;
}

EPD_ALWAYS_INLINE bool prv_pixel_drive(epd_fast_pixel_t pix, uint16_t hold_mask, bool follow,
                                       bool *lighten) {
  if (pix.remaining == 0U) {
    return false;
  }
  if (follow) {
    if (pix.remaining <= 1U) {
      return false;
    }
    if ((hold_mask & (1U << (pix.source * 4U + pix.target))) != 0U) {
      return false;
    }
  }
  *lighten = ((unsigned)pix.target * 64U) > pix.level;
  return true;
}

/* Exact fixed-point reciprocals ceil(65536 / r) for r = 2..15 (matches signed diff / r for
 * |diff|<=192). */
static const uint16_t s_recip16[16] = {
  0x0000U, 0x0000U, 0x8000U, 0x5556U, 0x4000U, 0x3334U, 0x2AABU, 0x2493U,
  0x2000U, 0x1C72U, 0x199AU, 0x1746U, 0x1556U, 0x13B2U, 0x124AU, 0x1112U,
};

EPD_ALWAYS_INLINE void prv_pixel_commit(epd_fast_pixel_t *pix, epd_fast_history_t *h,
                                        uint16_t hold_mask, bool did_follow) {
  if (pix->remaining == 0U) {
    return;
  }
  bool dummy = false;
  unsigned steps = 1U;
  if (did_follow && prv_pixel_drive(*pix, hold_mask, true, &dummy)) {
    steps = 2U;
  }
  if (steps > pix->remaining) {
    steps = pix->remaining;
  }
  const int tgt_level = (int)pix->target * 64;
  const bool darken = tgt_level < (int)pix->level;
  for (unsigned s = 0; s < steps; ++s) {
    const unsigned rem = pix->remaining;
    if (rem <= 1U) {
      pix->level = (uint8_t)tgt_level;
    } else {
      const int diff = tgt_level - (int)pix->level;
      const int step = (diff >= 0) ? (int)(((uint32_t)diff * s_recip16[rem]) >> 16)
                                   : -(int)(((uint32_t)(-diff) * s_recip16[rem]) >> 16);
      pix->level = (uint8_t)((int)pix->level + step);
    }
    pix->remaining--;
  }
  if (h != nullptr && (pix->target == 0U || pix->target == 3U)) {
    const unsigned count =
        (h->steps != 0U && h->darken == (uint8_t)darken) ? (unsigned)h->steps + steps : steps;
    h->darken = (uint8_t)darken;
    h->steps = (uint8_t)(count > 15U ? 15U : count);
  }
}

/* ============================================================================
 * Seeding after full clean binary refresh
 * ============================================================================ */

void epd_fast_plan_seed_binary(struct epd_fast_plan *p, const uint8_t *binary_1bpp) {
  const uint32_t mono_bytes = (uint32_t)p->row_bytes * p->height;
  p->pending = 0U;
  p->hold_end_pending = false;

  if (p->mode == EPD_FAST_PLAN_MONO_FULL) {
    memcpy(p->mem.target, binary_1bpp, mono_bytes);
    memset(p->mem.mono_counts, 0, 4U * mono_bytes);
    memset(p->mono_row_active, 0, sizeof(p->mono_row_active));
    p->mono_y0 = p->height;
    p->mono_y1 = 0U;
    p->mono_plane3_used = false;
    p->mono_multi_pulse = p->height > EPD_FAST_MONO_ROW_BITS;
    p->seeded = true;
    return;
  }
  if (p->mode == EPD_FAST_PLAN_MONO_TILED) {
    memcpy(p->mem.target, binary_1bpp, mono_bytes);
    memset(p->mem.active, 0, mono_bytes);
    memset(p->mem.tile_map, 0, (p->tiles + 1U) / 2U);
    p->seeded = true;
    return;
  }

  /* Populate 2bpp target/settled buffer with clean K(0) / W(3). */
  const uint32_t row_2bpp = (uint32_t)p->width / 4U;
  for (uint16_t y = 0; y < p->height; ++y) {
    const uint8_t *src = binary_1bpp + (uint32_t)y * p->row_bytes;
    uint8_t *dst = p->mem.target + (uint32_t)y * row_2bpp;
    for (uint16_t b = 0; b < p->row_bytes; ++b) {
      const uint8_t v = src[b];
      dst[b * 2U] = s_nibble_to_2bpp[v >> 4];
      dst[b * 2U + 1U] = s_nibble_to_2bpp[v & 0x0FU];
    }
  }

  if (p->mode == EPD_FAST_PLAN_GRAY_FULL) {
    const uint32_t total = (uint32_t)p->width * p->height;
    for (uint32_t i = 0; i < total; ++i) {
      const bool w = (binary_1bpp[i >> 3] & (0x80U >> (i & 7U))) != 0U;
      const uint8_t shade = w ? 3U : 0U;
      p->mem.pixels[i] = (epd_fast_pixel_t){
        .level = (uint8_t)(shade * 64U),
        .remaining = 0U,
        .target = shade,
        .source = shade
      };
      if (p->mem.history != nullptr) {
        p->mem.history[i] = (epd_fast_history_t){.origin = 4U};
      }
    }
    memset(p->mem.active, 0, mono_bytes);
  } else {
    memset(p->mem.tile_map, 0, p->tiles);
    for (uint8_t s = 0; s < p->pool_slots; ++s) {
      p->mem.pool_free[s] = (uint8_t)(p->pool_slots - 1U - s);
    }
    p->slots_free = p->pool_slots;
  }
  p->seeded = true;
}

/* ============================================================================
 * GRAY_POOL tile helpers (8x4 tiles, 32 pixels/slot = 64 B/slot)
 * ============================================================================ */

static epd_fast_pixel_t *prv_pool_slot(const struct epd_fast_plan *p, uint8_t entry) {
  return p->mem.pixels + (uint32_t)(entry - 1U) * EPD_FAST_POOL_TILE_PX;
}

static uint8_t prv_pool_alloc_tile(struct epd_fast_plan *p, uint16_t tx, uint16_t ty) {
  const uint32_t tile = (uint32_t)ty * p->tile_w + tx;
  const uint8_t entry = p->mem.tile_map[tile];
  if (entry != 0U) {
    return entry;
  }
  if (p->slots_free == 0U) {
    /* Spill tile to coarse drive (7 pulses max); counts as 1 pending unit. */
    p->mem.tile_map[tile] = (uint8_t)(POOL_SPILL_TAG | 7U);
    p->pending++;
    p->stats.pool_spills++;
    return p->mem.tile_map[tile];
  }
  const uint8_t slot = p->mem.pool_free[--p->slots_free];
  const uint8_t used = (uint8_t)(p->pool_slots - p->slots_free);
  if (used > p->stats.peak_pool_used) {
    p->stats.peak_pool_used = used;
  }
  const uint8_t new_entry = (uint8_t)(slot + 1U);
  p->mem.tile_map[tile] = new_entry;

  /* Initialize all 32 pixels of the slot from the currently settled 2bpp plane. */
  epd_fast_pixel_t *pix = prv_pool_slot(p, new_entry);
  const uint32_t row_2bpp = (uint32_t)p->width / 4U;
  const uint16_t y0 = (uint16_t)(ty * EPD_FAST_POOL_TILE_H);
  const uint16_t x0 = (uint16_t)(tx * EPD_FAST_POOL_TILE_W);
  for (unsigned ry = 0; ry < EPD_FAST_POOL_TILE_H; ++ry) {
    const uint16_t y = (uint16_t)(y0 + ry);
    if (y >= p->height) {
      memset(pix + ry * EPD_FAST_POOL_TILE_W, 0, EPD_FAST_POOL_TILE_W * sizeof(*pix));
      continue;
    }
    const uint8_t *src = p->mem.target + (uint32_t)y * row_2bpp + (x0 >> 2);
    const uint16_t packed2 = (uint16_t)src[0] | ((uint16_t)src[1] << 8);
    for (unsigned rx = 0; rx < EPD_FAST_POOL_TILE_W; ++rx) {
      const uint8_t s = (uint8_t)((packed2 >> (rx * 2U)) & 3U);
      pix[ry * EPD_FAST_POOL_TILE_W + rx] = (epd_fast_pixel_t){
        .level = (uint8_t)(s * 64U),
        .remaining = 0U,
        .target = s,
        .source = s
      };
    }
  }
  return new_entry;
}

static void prv_pool_free_tile(struct epd_fast_plan *p, uint32_t tile, uint8_t entry) {
  p->mem.tile_map[tile] = 0U;
  p->mem.pool_free[p->slots_free++] = (uint8_t)(entry - 1U);
}

/* ============================================================================
 * MONO_FULL bit-sliced counter helpers (4 planes of 4-bit counters)
 * ============================================================================ */

static inline void prv_mono_row_set(struct epd_fast_plan *p, uint16_t y) {
  if (y < EPD_FAST_MONO_ROW_BITS) {
    p->mono_row_active[y >> 5] |= 1U << (y & 31U);
  }
}

static inline void prv_mono_row_clear(struct epd_fast_plan *p, uint16_t y) {
  if (y < EPD_FAST_MONO_ROW_BITS) {
    p->mono_row_active[y >> 5] &= ~(1U << (y & 31U));
  }
}

static inline bool prv_mono_row_is_set(const struct epd_fast_plan *p, uint16_t y) {
  if (y >= EPD_FAST_MONO_ROW_BITS) {
    return true;
  }
  return (p->mono_row_active[y >> 5] & (1U << (y & 31U))) != 0U;
}

bool epd_fast_plan_track_motion_band(const struct epd_fast_plan *p, uint16_t first, uint16_t rows,
                                     uint8_t *driven, uint8_t *columns) {
  if (!driven || p->mode != EPD_FAST_PLAN_MONO_FULL || p->mono_multi_pulse) {
    return false;
  }
  memset(columns, 0, p->row_bytes);
  // Inactive rows may still contain bits from an earlier scan.
  for (unsigned y = first; y < (unsigned)first + rows && y < p->height; ++y) {
    if (y < p->mono_y0 || y > p->mono_y1 || !prv_mono_row_is_set(p, y)) {
      continue;
    }
    const size_t start = y * p->row_bytes;
    const uint8_t *src = p->mem.mono_counts + start;
    uint8_t *dst = driven + start;
    unsigned x = 0;
    for (; x + 4 <= p->row_bytes; x += 4) {
      uint32_t mask, old;
      memcpy(&mask, src + x, 4);
      if (mask) {
        memcpy(&old, columns + x, 4);
        old |= mask;
        memcpy(columns + x, &old, 4);
        memcpy(&old, dst + x, 4);
        mask |= old;
        memcpy(dst + x, &mask, 4);
      }
    }
    for (; x < p->row_bytes; ++x) {
      columns[x] |= src[x];
      dst[x] |= src[x];
    }
  }
  return true;
}

void epd_fast_plan_begin_motion(struct epd_fast_plan *p) {
  const uint32_t bytes = (uint32_t)p->row_bytes * p->height;
  p->mode = EPD_FAST_PLAN_MONO_FULL;
  p->pending = 0;
  p->hold_end_pending = false;
  p->mono_y0 = p->height;
  p->mono_y1 = 0;
  p->mono_plane3_used = false;
  p->mono_multi_pulse = p->height > EPD_FAST_MONO_ROW_BITS;
  memset(p->mono_row_active, 0, sizeof(p->mono_row_active));
  memset(p->mem.mono_counts + bytes, 0, 3 * bytes);
  // Read two packed bytes before writing one, so the target can shrink in place.
  // Unequal shade bits (01 or 10) need one pulse back to the nearest binary rail.
  uint8_t *target = p->mem.target;
  for (uint16_t y = 0; y < p->height; y++) {
    uint32_t before = p->pending;
    for (uint16_t x = 0; x < p->row_bytes; x++) {
      const uint32_t i = (uint32_t)y * p->row_bytes + x;
      const uint8_t a = target[2 * i], b = target[2 * i + 1];
      target[i] = (s_spill_lut[a] & 0xf0) | (s_spill_lut[b] >> 4);
      const uint8_t mask = (s_spill_lut[(uint8_t)(a ^ (a << 1))] & 0xf0) |
                           (s_spill_lut[(uint8_t)(b ^ (b << 1))] >> 4);
      p->mem.mono_counts[i] = mask;
      if (mask) {
        p->pending += __builtin_popcount(mask);
      }
    }
    if (before != p->pending) {
      prv_mono_row_set(p, y);
      if (y < p->mono_y0) {
        p->mono_y0 = y;
      }
      p->mono_y1 = y;
    }
  }
}

static uint32_t prv_mono_submit_row(struct epd_fast_plan *p, uint16_t y, const uint8_t *row_1bpp) {
  const uint32_t row_off = (uint32_t)y * p->row_bytes;
  uint8_t *dst = p->mem.target + row_off;
  if (memcmp(dst, row_1bpp, p->row_bytes) == 0) {
    return 0U;
  }
  const uint8_t bp = p->cfg.mono_black_pulses;
  const uint8_t wp = p->cfg.mono_white_pulses;
  // A one-pulse transition needs only a dirty bit. Keep the general counters until
  // every pending multi-pulse transition has drained, even after a dose change.
  const bool fresh = !prv_mono_row_is_set(p, y);
  if (bp != 1U || wp != 1U) {
    p->mono_multi_pulse = true;
  }
  if (!p->mono_multi_pulse &&
      (((uintptr_t)dst | (uintptr_t)row_1bpp | (uintptr_t)p->mem.mono_counts | p->row_bytes) &
       3U) == 0) {
    uint8_t *bits = __builtin_assume_aligned(p->mem.mono_counts + row_off, 4);
    dst = __builtin_assume_aligned(dst, 4);
    row_1bpp = __builtin_assume_aligned(row_1bpp, 4);
    uint32_t changed = 0;
    for (unsigned i = 0; i < p->row_bytes; i += 4) {
      uint32_t old, next, active;
      memcpy(&old, dst + i, 4);
      memcpy(&next, row_1bpp + i, 4);
      uint32_t diff = old ^ next;
      if (fresh) {
        memcpy(bits + i, &diff, 4);
        if (diff) {
          changed += __builtin_popcount(diff);
        }
        continue;
      }
      if (!diff) {
        continue;
      }
      memcpy(&active, bits + i, 4);
      unsigned n = __builtin_popcount(diff);
      changed += n;
      p->pending += active ? __builtin_popcount(diff & ~active) : n;
      active |= diff;
      memcpy(bits + i, &active, 4);
      memcpy(dst + i, &next, 4);
    }
    if (fresh) {
      memcpy(dst, row_1bpp, p->row_bytes);
      p->pending += changed;
    }
    p->stats.retargets += changed;
    prv_mono_row_set(p, y);
    p->mono_y0 = p->mono_y0 < y ? p->mono_y0 : y;
    p->mono_y1 = p->mono_y1 > y ? p->mono_y1 : y;
    return changed;
  }
  if (fresh) {
    memset(p->mem.mono_counts + row_off, 0, p->row_bytes);
  }
  if (bp > 7U || wp > 7U) {
    p->mono_plane3_used = true;
  }
  const bool use_p3 = p->mono_plane3_used;
  const uint32_t plane_sz = (uint32_t)p->row_bytes * p->height;
  uint8_t *p0 = p->mem.mono_counts + row_off;
  uint8_t *p1 = p0 + plane_sz;
  uint8_t *p2 = p1 + plane_sz;
  uint8_t *p3 = p2 + plane_sz;
  const uint32_t b0_m = (bp & 1U) ? UINT32_MAX : 0U;
  const uint32_t b1_m = (bp & 2U) ? UINT32_MAX : 0U;
  const uint32_t b2_m = (bp & 4U) ? UINT32_MAX : 0U;
  const uint32_t b3_m = (bp & 8U) ? UINT32_MAX : 0U;
  const uint32_t w0_m = (wp & 1U) ? UINT32_MAX : 0U;
  const uint32_t w1_m = (wp & 2U) ? UINT32_MAX : 0U;
  const uint32_t w2_m = (wp & 4U) ? UINT32_MAX : 0U;
  const uint32_t w3_m = (wp & 8U) ? UINT32_MAX : 0U;
  uint32_t changed_px = 0U;
  uint16_t bx = 0U;
  while (bx + 4U <= p->row_bytes) {
    uint32_t cur_w, nxt_w;
    memcpy(&cur_w, dst + bx, sizeof(cur_w));
    memcpy(&nxt_w, row_1bpp + bx, sizeof(nxt_w));
    const uint32_t diff_w = cur_w ^ nxt_w;
    if (diff_w == 0U) {
      bx = (uint16_t)(bx + 4U);
      continue;
    }
    memcpy(dst + bx, &nxt_w, sizeof(nxt_w));
    uint32_t c0, c1, c2, c3 = 0U;
    memcpy(&c0, p0 + bx, sizeof(c0));
    memcpy(&c1, p1 + bx, sizeof(c1));
    memcpy(&c2, p2 + bx, sizeof(c2));
    if (use_p3) {
      memcpy(&c3, p3 + bx, sizeof(c3));
    }
    const uint32_t was_active = (c0 | c1 | c2 | c3) & diff_w;
    const uint32_t b_src = ~nxt_w;
    const uint32_t keep = ~diff_w;
    /* Always reload full pulse budget on every flip so rapid reversals never stall mid-gray. */
    c0 = (c0 & keep) | (((b_src & b0_m) | (nxt_w & w0_m)) & diff_w);
    c1 = (c1 & keep) | (((b_src & b1_m) | (nxt_w & w1_m)) & diff_w);
    c2 = (c2 & keep) | (((b_src & b2_m) | (nxt_w & w2_m)) & diff_w);
    memcpy(p0 + bx, &c0, sizeof(c0));
    memcpy(p1 + bx, &c1, sizeof(c1));
    memcpy(p2 + bx, &c2, sizeof(c2));
    if (use_p3) {
      c3 = (c3 & keep) | (((b_src & b3_m) | (nxt_w & w3_m)) & diff_w);
      memcpy(p3 + bx, &c3, sizeof(c3));
    }
    const unsigned n = (unsigned)__builtin_popcount(diff_w);
    p->pending += (unsigned)__builtin_popcount(diff_w & ~was_active);
    p->stats.retargets += n;
    changed_px += n;
    bx = (uint16_t)(bx + 4U);
  }
  for (; bx < p->row_bytes; ++bx) {
    const uint8_t nxt = row_1bpp[bx];
    const uint8_t diff = dst[bx] ^ nxt;
    if (diff == 0U) {
      continue;
    }
    dst[bx] = nxt;
    const uint8_t c3_old = use_p3 ? p3[bx] : 0U;
    const uint8_t was_active = (uint8_t)((p0[bx] | p1[bx] | p2[bx] | c3_old) & diff);
    const uint8_t b_src = (uint8_t)~nxt;
    const uint8_t keep = (uint8_t)~diff;
    p0[bx] =
        (uint8_t)((p0[bx] & keep) | (((b_src & (uint8_t)b0_m) | (nxt & (uint8_t)w0_m)) & diff));
    p1[bx] =
        (uint8_t)((p1[bx] & keep) | (((b_src & (uint8_t)b1_m) | (nxt & (uint8_t)w1_m)) & diff));
    p2[bx] =
        (uint8_t)((p2[bx] & keep) | (((b_src & (uint8_t)b2_m) | (nxt & (uint8_t)w2_m)) & diff));
    if (use_p3) {
      p3[bx] =
          (uint8_t)((c3_old & keep) | (((b_src & (uint8_t)b3_m) | (nxt & (uint8_t)w3_m)) & diff));
    }
    const unsigned n = (unsigned)__builtin_popcount(diff);
    p->pending += (unsigned)__builtin_popcount((uint8_t)(diff & (uint8_t)~was_active));
    p->stats.retargets += n;
    changed_px += n;
  }
  if (changed_px != 0U) {
    prv_mono_row_set(p, y);
    if (y < p->mono_y0) {
      p->mono_y0 = y;
    }
    if (y > p->mono_y1) {
      p->mono_y1 = y;
    }
  }
  return changed_px;
}

/* ============================================================================
 * MONO_TILED helpers (exact per-pixel active mask + packed 4-bit 8x4 tile timers)
 * ============================================================================ */

static inline uint8_t prv_tiled_get_rem(const struct epd_fast_plan *p, uint32_t tile) {
  const uint8_t b = p->mem.tile_map[tile >> 1];
  return (tile & 1U) ? (uint8_t)(b >> 4) : (uint8_t)(b & 0x0FU);
}

static inline void prv_tiled_set_rem(struct epd_fast_plan *p, uint32_t tile, uint8_t val) {
  uint8_t *b = &p->mem.tile_map[tile >> 1];
  if (tile & 1U) {
    *b = (uint8_t)((*b & 0x0FU) | ((val & 0x0FU) << 4));
  } else {
    *b = (uint8_t)((*b & 0xF0U) | (val & 0x0FU));
  }
}

static uint32_t prv_tiled_submit_row(struct epd_fast_plan *p, uint16_t y, const uint8_t *row_1bpp) {
  const uint32_t row_off = (uint32_t)y * p->row_bytes;
  uint8_t *dst = p->mem.target + row_off;
  if (memcmp(dst, row_1bpp, p->row_bytes) == 0) {
    return 0U;
  }
  const uint32_t tile_row_base = (uint32_t)(y / EPD_FAST_POOL_TILE_H) * p->tile_w;
  uint32_t changed_px = 0U;
  for (uint16_t bx = 0; bx < p->row_bytes; ++bx) {
    const uint8_t nxt = row_1bpp[bx];
    const uint8_t diff = dst[bx] ^ nxt;
    if (diff == 0U) {
      continue;
    }
    dst[bx] = nxt;
    p->mem.active[row_off + bx] |= diff;
    const uint8_t b_p = (diff & (uint8_t)~nxt) ? p->cfg.mono_black_pulses : 0U;
    const uint8_t w_p = (diff & nxt) ? p->cfg.mono_white_pulses : 0U;
    const uint8_t need = b_p > w_p ? b_p : w_p;
    const uint32_t tile = tile_row_base + bx;
    const uint8_t old_rem = prv_tiled_get_rem(p, tile);
    if (old_rem == 0U) {
      p->pending++;
    }
    if (need > old_rem) {
      prv_tiled_set_rem(p, tile, need);
    }
    const unsigned n = (unsigned)__builtin_popcount(diff);
    p->stats.retargets += n;
    changed_px += n;
  }
  return changed_px;
}

/* ============================================================================
 * Row submission APIs (2bpp, 1bpp, ARGB2222)
 * ============================================================================ */

uint32_t epd_fast_plan_submit_row_2bpp(struct epd_fast_plan *p, uint16_t y,
                                       const uint8_t *row_2bpp) {
  if (!p->seeded || y >= p->height) {
    return 0U;
  }
  if (p->mode == EPD_FAST_PLAN_MONO_FULL || p->mode == EPD_FAST_PLAN_MONO_TILED) {
    uint8_t row_1bpp[128]; /* Supports up to 1024 px width on stack. */
    if (p->row_bytes > sizeof(row_1bpp)) {
      return 0U;
    }
    for (uint16_t bx = 0; bx < p->row_bytes; ++bx) {
      const uint8_t a = row_2bpp[bx * 2U];
      const uint8_t b = row_2bpp[bx * 2U + 1U];
      row_1bpp[bx] = (uint8_t)((s_spill_lut[a] & 0xF0U) | (s_spill_lut[b] >> 4));
    }
    return (p->mode == EPD_FAST_PLAN_MONO_TILED) ? prv_tiled_submit_row(p, y, row_1bpp)
                                                 : prv_mono_submit_row(p, y, row_1bpp);
  }

  const uint32_t row_stride = (uint32_t)p->width / 4U;
  uint8_t *settled = p->mem.target + (uint32_t)y * row_stride;
  if (memcmp(settled, row_2bpp, row_stride) == 0) {
    return 0U;
  }

  uint32_t changed_px = 0U;
  if (p->mode == EPD_FAST_PLAN_GRAY_FULL) {
    const uint32_t row_px = (uint32_t)y * p->width;
    const uint32_t row_mask = (uint32_t)y * p->row_bytes;
    for (uint16_t g = 0; g < row_stride; ++g) {
      const uint8_t inc = row_2bpp[g];
      if (inc == settled[g]) {
        continue;
      }
      settled[g] = inc;
      const uint16_t x0 = (uint16_t)(g * 4U);
      for (unsigned k = 0; k < 4U; ++k) {
        const uint16_t x = (uint16_t)(x0 + k);
        const uint32_t idx = row_px + x;
        const uint8_t target = (uint8_t)((inc >> (k * 2U)) & 3U);
        epd_fast_pixel_t pix = p->mem.pixels[idx];
        if (target == pix.target) {
          continue;
        }
        const bool was_pending = pix.remaining != 0U;
        epd_fast_history_t *hist = p->mem.history ? &p->mem.history[idx] : nullptr;
        prv_retarget(p, &pix, hist, target);
        p->mem.pixels[idx] = pix;
        const uint8_t bit = (uint8_t)(0x80U >> (x & 7U));
        uint8_t *act = &p->mem.active[row_mask + (x >> 3)];
        if (pix.remaining != 0U) {
          *act |= bit;
          if (!was_pending) {
            p->pending++;
          }
        } else {
          *act &= (uint8_t)~bit;
          if (was_pending) {
            p->pending--;
          }
        }
        changed_px++;
      }
    }
    return changed_px;
  }

  /* EPD_FAST_PLAN_GRAY_POOL: process 8 pixels (2 target bytes = 1 tile column) at a time. */
  const uint16_t ty = (uint16_t)(y / EPD_FAST_POOL_TILE_H);
  const unsigned ry = y % EPD_FAST_POOL_TILE_H;
  for (uint16_t tx = 0; tx < p->tile_w; ++tx) {
    const uint8_t n0 = row_2bpp[tx * 2U];
    const uint8_t n1 = row_2bpp[tx * 2U + 1U];
    if (n0 == settled[tx * 2U] && n1 == settled[tx * 2U + 1U]) {
      continue;
    }
    /* Allocate slot BEFORE overwriting settled so unchanged neighbors inherit old settled shade. */
    const uint8_t entry = prv_pool_alloc_tile(p, tx, ty);
    settled[tx * 2U] = n0;
    settled[tx * 2U + 1U] = n1;
    const uint16_t packed2 = (uint16_t)n0 | ((uint16_t)n1 << 8);
    if (entry >= POOL_REFINE_TAG) {
      /* Reset spilled/refining tile countdown to full 7 pulses (pending already accounts for it).
       */
      p->mem.tile_map[(uint32_t)ty * p->tile_w + tx] = (uint8_t)(POOL_SPILL_TAG | 7U);
      changed_px += 8U;
      continue;
    }
    epd_fast_pixel_t *row_pix = prv_pool_slot(p, entry) + ry * EPD_FAST_POOL_TILE_W;
    for (unsigned rx = 0; rx < EPD_FAST_POOL_TILE_W; ++rx) {
      const uint8_t target = (uint8_t)((packed2 >> (rx * 2U)) & 3U);
      if (target == row_pix[rx].target) {
        continue;
      }
      const bool was_pending = row_pix[rx].remaining != 0U;
      prv_retarget(p, &row_pix[rx], nullptr, target);
      if (row_pix[rx].remaining != 0U && !was_pending) {
        p->pending++;
      } else if (row_pix[rx].remaining == 0U && was_pending) {
        p->pending--;
      }
      changed_px++;
    }
  }
  return changed_px;
}

void epd_fast_plan_expand_row(const uint8_t *row_1bpp, uint8_t *row_2bpp, uint16_t bytes) {
  for (uint16_t bx = 0; bx < bytes; ++bx) {
    const uint8_t v = row_1bpp[bx];
    row_2bpp[bx * 2U] = s_nibble_to_2bpp[v >> 4];
    row_2bpp[bx * 2U + 1U] = s_nibble_to_2bpp[v & 0x0FU];
  }
}

uint32_t epd_fast_plan_submit_row_1bpp(struct epd_fast_plan *p, uint16_t y,
                                       const uint8_t *row_1bpp) {
  if (!p->seeded || y >= p->height) {
    return 0U;
  }
  if (p->mode == EPD_FAST_PLAN_MONO_FULL) {
    return prv_mono_submit_row(p, y, row_1bpp);
  }
  if (p->mode == EPD_FAST_PLAN_MONO_TILED) {
    return prv_tiled_submit_row(p, y, row_1bpp);
  }
  uint8_t row_2bpp[256]; /* Supports up to 1024 px width on stack. */
  if ((uint32_t)p->width / 4U > sizeof(row_2bpp)) {
    return 0U;
  }
  epd_fast_plan_expand_row(row_1bpp, row_2bpp, p->row_bytes);
  return epd_fast_plan_submit_row_2bpp(p, y, row_2bpp);
}

uint32_t epd_fast_plan_submit_row_argb2222(struct epd_fast_plan *p, uint16_t y,
                                           const uint8_t *argb_row, bool flip_x) {
  if (!p->seeded || y >= p->height) {
    return 0U;
  }
  if (p->mode == EPD_FAST_PLAN_MONO_TILED || p->mode == EPD_FAST_PLAN_MONO_FULL) {
    uint8_t row_1bpp[128];
    if (p->row_bytes > sizeof(row_1bpp)) {
      return 0U;
    }
    epd_fast_plan_argb2222_row_to_1bpp(argb_row, p->width, y, flip_x, row_1bpp);
    return (p->mode == EPD_FAST_PLAN_MONO_TILED) ? prv_tiled_submit_row(p, y, row_1bpp)
                                                 : prv_mono_submit_row(p, y, row_1bpp);
  }
  uint8_t row_2bpp[256]; /* Supports up to 1024 px width on stack. */
  const uint16_t row_stride = (uint16_t)(p->width / 4U);
  if (row_stride > sizeof(row_2bpp)) {
    return 0U;
  }
  if (!flip_x) {
    for (uint16_t g = 0; g < row_stride; ++g) {
      const uint8_t *q = argb_row + g * 4U;
      uint32_t word;
      memcpy(&word, q, sizeof(word));
      if (word == 0xFFFFFFFFU) {
        row_2bpp[g] = 0xFFU;
      } else if (word == 0xC0C0C0C0U) {
        row_2bpp[g] = 0x00U;
      } else {
        row_2bpp[g] =
            (uint8_t)(s_rgb64_shade[q[0] & 0x3FU] | (s_rgb64_shade[q[1] & 0x3FU] << 2) |
                      (s_rgb64_shade[q[2] & 0x3FU] << 4) | (s_rgb64_shade[q[3] & 0x3FU] << 6));
      }
    }
  } else {
    for (uint16_t g = 0; g < row_stride; ++g) {
      const uint16_t rx = (uint16_t)(p->width - 1U - g * 4U);
      row_2bpp[g] = (uint8_t)(s_rgb64_shade[argb_row[rx] & 0x3FU] |
                              (s_rgb64_shade[argb_row[rx - 1U] & 0x3FU] << 2) |
                              (s_rgb64_shade[argb_row[rx - 2U] & 0x3FU] << 4) |
                              (s_rgb64_shade[argb_row[rx - 3U] & 0x3FU] << 6));
    }
  }
  return epd_fast_plan_submit_row_2bpp(p, y, row_2bpp);
}

/* ============================================================================
 * Scan bounds, band mask emission, and post-scan commit
 * ============================================================================ */

static inline bool prv_spill_tile_has_bw(const struct epd_fast_plan *p, uint32_t tile) {
  const uint16_t ty = (uint16_t)(tile / p->tile_w);
  const uint16_t tx = (uint16_t)(tile % p->tile_w);
  const uint16_t y0 = (uint16_t)(ty * EPD_FAST_POOL_TILE_H);
  const uint32_t row_2bpp = (uint32_t)p->width / 4U;
  for (uint16_t ry = 0; ry < EPD_FAST_POOL_TILE_H && (uint32_t)y0 + ry < p->height; ++ry) {
    const uint8_t *settled = p->mem.target + (uint32_t)(y0 + ry) * row_2bpp;
    const uint16_t packed2 = (uint16_t)settled[tx * 2U] | ((uint16_t)settled[tx * 2U + 1U] << 8);
    /* Bit 2k of (packed2 ^ (packed2 >> 1)) & 0x5555 is 0 iff shade k is K(00) or W(11). */
    if (((packed2 ^ (packed2 >> 1)) & 0x5555U) != 0x5555U) {
      return true;
    }
  }
  return false;
}

static inline uint32_t prv_emit_row_gray_full(const struct epd_fast_plan *p, uint16_t y,
                                              bool follow, uint8_t *blk, uint8_t *wht) {
  const uint32_t row_mask = (uint32_t)y * p->row_bytes;
  const uint32_t row_px = (uint32_t)y * p->width;
  const uint16_t hold_mask = p->cfg.hold_mask;
  const uint8_t *act = p->mem.active + row_mask;
  uint32_t driven = 0U;
  uint16_t bx = 0U;
  while (bx + 4U <= p->row_bytes) {
    uint32_t word;
    memcpy(&word, act + bx, sizeof(word));
    if (word == 0U) {
      if (blk != nullptr) {
        memset(blk + bx, 0, 4U);
      }
      if (wht != nullptr) {
        memset(wht + bx, 0, 4U);
      }
      bx = (uint16_t)(bx + 4U);
      continue;
    }
    for (unsigned k = 0U; k < 4U; ++k, ++bx) {
      uint8_t bits = act[bx];
      uint8_t b = 0U, w = 0U;
      while (bits != 0U) {
        const unsigned tz = (unsigned)__builtin_ctz(bits);
        const uint8_t bit = (uint8_t)(1U << tz);
        const unsigned x = (unsigned)bx * 8U + (7U - tz);
        bool lighten = false;
        if (prv_pixel_drive(p->mem.pixels[row_px + x], hold_mask, follow, &lighten)) {
          if (lighten) {
            w |= bit;
          } else {
            b |= bit;
          }
          driven++;
        }
        bits &= (uint8_t)~bit;
      }
      if (blk != nullptr) {
        blk[bx] = b;
      }
      if (wht != nullptr) {
        wht[bx] = w;
      }
    }
  }
  for (; bx < p->row_bytes; ++bx) {
    uint8_t bits = act[bx];
    uint8_t b = 0U, w = 0U;
    while (bits != 0U) {
      const unsigned tz = (unsigned)__builtin_ctz(bits);
      const uint8_t bit = (uint8_t)(1U << tz);
      const unsigned x = (unsigned)bx * 8U + (7U - tz);
      bool lighten = false;
      if (prv_pixel_drive(p->mem.pixels[row_px + x], hold_mask, follow, &lighten)) {
        if (lighten) {
          w |= bit;
        } else {
          b |= bit;
        }
        driven++;
      }
      bits &= (uint8_t)~bit;
    }
    if (blk != nullptr) {
      blk[bx] = b;
    }
    if (wht != nullptr) {
      wht[bx] = w;
    }
  }
  return driven;
}

static inline uint32_t prv_emit_row_gray_pool(const struct epd_fast_plan *p, uint16_t y,
                                              bool follow, uint8_t *blk, uint8_t *wht) {
  const uint16_t ty = (uint16_t)(y / EPD_FAST_POOL_TILE_H);
  const unsigned ry = y % EPD_FAST_POOL_TILE_H;
  const uint8_t *trow = p->mem.tile_map + (uint32_t)ty * p->tile_w;
  const uint32_t row_2bpp = (uint32_t)p->width / 4U;
  const uint8_t *settled = p->mem.target + (uint32_t)y * row_2bpp;
  const uint16_t hold_mask = p->cfg.hold_mask;
  const bool need_count = (blk == nullptr && wht == nullptr);
  uint32_t driven = 0U;

  for (uint16_t tx = 0; tx < p->tile_w; ++tx) {
    const uint8_t entry = trow[tx];
    uint8_t b = 0U, w = 0U;
    if (entry == 0U) {
      /* Settled tile: zero drive. */
    } else if (entry >= POOL_SPILL_TAG) {
      const uint8_t rem = (uint8_t)(entry & 0x0FU);
      if (rem != 0U && !(follow && rem <= 1U)) {
        const uint8_t n0 = settled[tx * 2U];
        const uint8_t n1 = settled[tx * 2U + 1U];
        if (!follow && rem > 3U) {
          w = (uint8_t)((s_spill_lut[n0] & 0xF0U) | (s_spill_lut[n1] >> 4));
          b = (uint8_t)~w;
        } else {
          w = (uint8_t)((s_spill_lut[n0] << 4) | (s_spill_lut[n1] & 0x0FU));
          b = (uint8_t)((s_spill_lut[(uint8_t)~n0] << 4) | (s_spill_lut[(uint8_t)~n1] & 0x0FU));
        }
        if (need_count) {
          driven += (unsigned)__builtin_popcount((uint8_t)(b | w));
        }
      }
    } else if (entry >= POOL_REFINE_TAG) {
      /* Post-clean gray refinement: L(2) gets Black pulses, D(1) gets White, K/W hold 0 V. */
      const uint8_t rem = (uint8_t)(entry & 0x0FU);
      if (!follow && rem != 0U) {
        const uint8_t n0 = settled[tx * 2U];
        const uint8_t n1 = settled[tx * 2U + 1U];
        const uint8_t all_w = (uint8_t)((s_spill_lut[n0] & 0xF0U) | (s_spill_lut[n1] >> 4));
        const uint8_t bw_w = (uint8_t)((s_spill_lut[n0] << 4) | (s_spill_lut[n1] & 0x0FU));
        const uint8_t bw_k =
            (uint8_t)((s_spill_lut[(uint8_t)~n0] << 4) | (s_spill_lut[(uint8_t)~n1] & 0x0FU));
        b = (uint8_t)(all_w & (uint8_t)~bw_w);
        w = (uint8_t)((uint8_t)(~all_w) & (uint8_t)~bw_k);
        if (need_count) {
          driven += (unsigned)__builtin_popcount((uint8_t)(b | w));
        }
      }
    } else {
      const epd_fast_pixel_t *pix = prv_pool_slot(p, entry) + ry * EPD_FAST_POOL_TILE_W;
      uint8_t bit = 0x80U;
      for (unsigned rx = 0; rx < EPD_FAST_POOL_TILE_W; ++rx, bit >>= 1) {
        const epd_fast_pixel_t px = pix[rx];
        if (px.remaining == 0U) {
          continue;
        }
        if (follow &&
            (px.remaining <= 1U || ((hold_mask >> (px.source * 4U + px.target)) & 1U) != 0U)) {
          continue;
        }
        if (((unsigned)px.target * 64U) > px.level) {
          w |= bit;
        } else {
          b |= bit;
        }
        if (need_count) {
          driven++;
        }
      }
    }
    if (blk != nullptr) {
      blk[tx] = b;
    }
    if (wht != nullptr) {
      wht[tx] = w;
    }
  }
  return driven;
}

static inline uint32_t prv_emit_row_mono(const struct epd_fast_plan *p, uint16_t y, bool follow,
                                         uint8_t *blk, uint8_t *wht) {
  if (y < p->mono_y0 || y > p->mono_y1 || !prv_mono_row_is_set(p, y)) {
    if (blk != nullptr) {
      memset(blk, 0, p->row_bytes);
    }
    if (wht != nullptr) {
      memset(wht, 0, p->row_bytes);
    }
    return 0U;
  }
  const uint32_t row_off = (uint32_t)y * p->row_bytes;
  const uint32_t plane_sz = (uint32_t)p->row_bytes * p->height;
  const bool use_p3 = p->mono_plane3_used;
  const uint8_t *c0 = p->mem.mono_counts + row_off;
  const uint8_t *c1 = c0 + plane_sz;
  const uint8_t *c2 = c1 + plane_sz;
  const uint8_t *c3 = c2 + plane_sz;
  const uint8_t *tgt = p->mem.target + row_off;
  if (!follow && blk && wht &&
      (((uintptr_t)c0 | (uintptr_t)tgt | (uintptr_t)blk | (uintptr_t)wht | p->row_bytes) & 3U) ==
          0) {
    c0 = __builtin_assume_aligned(c0, 4);
    c1 = __builtin_assume_aligned(c1, 4);
    c2 = __builtin_assume_aligned(c2, 4);
    c3 = __builtin_assume_aligned(c3, 4);
    tgt = __builtin_assume_aligned(tgt, 4);
    blk = __builtin_assume_aligned(blk, 4);
    wht = __builtin_assume_aligned(wht, 4);
    for (unsigned i = 0; i < p->row_bytes; i += 4) {
      uint32_t active, value;
      memcpy(&active, c0 + i, 4);
      if (p->mono_multi_pulse) {
        uint32_t v1, v2, v3 = 0;
        memcpy(&v1, c1 + i, 4);
        memcpy(&v2, c2 + i, 4);
        if (use_p3) {
          memcpy(&v3, c3 + i, 4);
        }
        active |= v1 | v2 | v3;
      }
      memcpy(&value, tgt + i, 4);
      uint32_t b = active & ~value, w = active & value;
      memcpy(blk + i, &b, 4);
      memcpy(wht + i, &w, 4);
    }
    return 0;
  }
  /* For MONO, K->W is bit 3 and W->K is bit 12 in hold_mask. */
  const bool allow_w_follow = (p->cfg.hold_mask & (1U << 3)) == 0U;
  const bool allow_b_follow = (p->cfg.hold_mask & (1U << 12)) == 0U;
  const bool need_count = (blk == nullptr && wht == nullptr);
  uint32_t driven = 0U;
  uint16_t bx = 0U;
  while (bx + 4U <= p->row_bytes) {
    uint32_t v0, v1, v2, v3 = 0U;
    memcpy(&v0, c0 + bx, sizeof(v0));
    memcpy(&v1, c1 + bx, sizeof(v1));
    memcpy(&v2, c2 + bx, sizeof(v2));
    if (use_p3) {
      memcpy(&v3, c3 + bx, sizeof(v3));
    }
    const uint32_t active = follow ? (v1 | v2 | v3) : (v0 | v1 | v2 | v3);
    if (active == 0U) {
      if (blk != nullptr) {
        memset(blk + bx, 0, 4U);
      }
      if (wht != nullptr) {
        memset(wht + bx, 0, 4U);
      }
    } else {
      uint32_t t;
      memcpy(&t, tgt + bx, sizeof(t));
      const uint32_t w = (!follow || allow_w_follow) ? (active & t) : 0U;
      const uint32_t b = (!follow || allow_b_follow) ? (active & ~t) : 0U;
      if (blk != nullptr) {
        memcpy(blk + bx, &b, sizeof(b));
      }
      if (wht != nullptr) {
        memcpy(wht + bx, &w, sizeof(w));
      }
      if (need_count) {
        driven += (unsigned)__builtin_popcount(b | w);
      }
    }
    bx = (uint16_t)(bx + 4U);
  }
  for (; bx < p->row_bytes; ++bx) {
    /* Primary drives whenever count >= 1; follow drives whenever count >= 2 (c1|c2|c3 != 0). */
    const uint8_t v3 = use_p3 ? c3[bx] : 0U;
    const uint8_t active =
        follow ? (uint8_t)(c1[bx] | c2[bx] | v3) : (uint8_t)(c0[bx] | c1[bx] | c2[bx] | v3);
    const uint8_t t = tgt[bx];
    const uint8_t w = (!follow || allow_w_follow) ? (uint8_t)(active & t) : 0U;
    const uint8_t b = (!follow || allow_b_follow) ? (uint8_t)(active & (uint8_t)(~t)) : 0U;
    if (blk != nullptr) {
      blk[bx] = b;
    }
    if (wht != nullptr) {
      wht[bx] = w;
    }
    if (need_count) {
      driven += (unsigned)__builtin_popcount((uint8_t)(b | w));
    }
  }
  return driven;
}

static inline uint32_t prv_emit_row_mono_tiled(const struct epd_fast_plan *p, uint16_t y,
                                               bool follow, uint8_t *blk, uint8_t *wht) {
  const bool allow_follow = (p->cfg.hold_mask & ((1U << 3) | (1U << 12))) == 0U;
  if (follow && !allow_follow) {
    if (blk != nullptr) {
      memset(blk, 0, p->row_bytes);
    }
    if (wht != nullptr) {
      memset(wht, 0, p->row_bytes);
    }
    return 0U;
  }
  const uint32_t row_off = (uint32_t)y * p->row_bytes;
  const uint32_t tile_row_base = (uint32_t)(y / EPD_FAST_POOL_TILE_H) * p->tile_w;
  const uint8_t *act = p->mem.active + row_off;
  const uint8_t *tgt = p->mem.target + row_off;
  const bool need_count = (blk == nullptr && wht == nullptr);
  const bool even_base = (tile_row_base & 1U) == 0U;
  uint32_t driven = 0U;
  uint16_t bx = 0U;
  if (even_base) {
    const uint8_t *tmap = p->mem.tile_map + (tile_row_base >> 1);
    while (bx + 2U <= p->row_bytes) {
      const uint8_t pair = tmap[bx >> 1];
      if (pair == 0U) {
        if (blk != nullptr) {
          blk[bx] = 0U;
          blk[bx + 1U] = 0U;
        }
        if (wht != nullptr) {
          wht[bx] = 0U;
          wht[bx + 1U] = 0U;
        }
        bx = (uint16_t)(bx + 2U);
        continue;
      }
      for (unsigned k = 0U; k < 2U; ++k, ++bx) {
        const uint8_t rem = k ? (uint8_t)(pair >> 4) : (uint8_t)(pair & 0x0FU);
        uint8_t b = 0U, w = 0U;
        if (rem != 0U && !(follow && rem <= 1U)) {
          const uint8_t a = act[bx];
          if (a != 0U) {
            if (need_count) {
              driven += (unsigned)__builtin_popcount(a);
            } else {
              const uint8_t t = tgt[bx];
              w = (uint8_t)(a & t);
              b = (uint8_t)(a & (uint8_t)~t);
            }
          }
        }
        if (blk != nullptr) {
          blk[bx] = b;
        }
        if (wht != nullptr) {
          wht[bx] = w;
        }
      }
    }
  }
  for (; bx < p->row_bytes; ++bx) {
    const uint8_t rem = prv_tiled_get_rem(p, tile_row_base + bx);
    uint8_t b = 0U, w = 0U;
    if (rem != 0U && !(follow && rem <= 1U)) {
      const uint8_t a = act[bx];
      if (a != 0U) {
        if (need_count) {
          driven += (unsigned)__builtin_popcount(a);
        } else {
          const uint8_t t = tgt[bx];
          w = (uint8_t)(a & t);
          b = (uint8_t)(a & (uint8_t)~t);
        }
      }
    }
    if (blk != nullptr) {
      blk[bx] = b;
    }
    if (wht != nullptr) {
      wht[bx] = w;
    }
  }
  return driven;
}

uint32_t epd_fast_plan_scan_bounds(const struct epd_fast_plan *p, bool follow, uint16_t *first_row,
                                   uint16_t *last_row) {
  uint16_t first = p->height;
  uint16_t last = 0U;
  uint32_t total = 0U;

  if (!p->seeded || p->pending == 0U) {
    *first_row = p->height;
    *last_row = 0U;
    return 0U;
  }

  if (p->mode == EPD_FAST_PLAN_GRAY_POOL) {
    for (uint16_t ty = 0; ty < p->tile_h; ++ty) {
      const uint8_t *trow = p->mem.tile_map + (uint32_t)ty * p->tile_w;
      bool any_tile = false;
      for (uint16_t tx = 0; tx < p->tile_w; ++tx) {
        if (trow[tx] != 0U) {
          any_tile = true;
          break;
        }
      }
      if (!any_tile) {
        continue;
      }
      const uint16_t y_base = (uint16_t)(ty * EPD_FAST_POOL_TILE_H);
      for (uint16_t ry = 0; ry < EPD_FAST_POOL_TILE_H && (uint16_t)(y_base + ry) < p->height;
           ++ry) {
        const uint16_t y = (uint16_t)(y_base + ry);
        const uint32_t d = prv_emit_row_gray_pool(p, y, follow, nullptr, nullptr);
        if (d != 0U) {
          if (first == p->height) {
            first = y;
          }
          last = y;
          total += d;
        }
      }
    }
    *first_row = first;
    *last_row = last;
    return total;
  }

  if (p->mode == EPD_FAST_PLAN_MONO_TILED) {
    const bool allow_follow = (p->cfg.hold_mask & ((1U << 3) | (1U << 12))) == 0U;
    if (follow && !allow_follow) {
      *first_row = p->height;
      *last_row = 0U;
      return 0U;
    }
    for (uint16_t ty = 0; ty < p->tile_h; ++ty) {
      const uint32_t tile_row_base = (uint32_t)ty * p->tile_w;
      bool any_tile = false;
      for (uint16_t tx = 0; tx < p->tile_w; ++tx) {
        const uint8_t rem = prv_tiled_get_rem(p, tile_row_base + tx);
        if (rem != 0U && !(follow && rem <= 1U)) {
          any_tile = true;
          break;
        }
      }
      if (!any_tile) {
        continue;
      }
      const uint16_t y_base = (uint16_t)(ty * EPD_FAST_POOL_TILE_H);
      for (uint16_t ry = 0; ry < EPD_FAST_POOL_TILE_H && (uint16_t)(y_base + ry) < p->height;
           ++ry) {
        const uint16_t y = (uint16_t)(y_base + ry);
        const uint32_t d = prv_emit_row_mono_tiled(p, y, follow, nullptr, nullptr);
        if (d != 0U) {
          if (first == p->height) {
            first = y;
          }
          last = y;
          total += d;
        }
      }
    }
    *first_row = first;
    *last_row = last;
    return total;
  }

  if (p->mode == EPD_FAST_PLAN_GRAY_FULL && !follow) {
    /* Every active bit in GRAY_FULL has remaining > 0 and drives on primary; skip pixels array. */
    for (uint16_t y = 0; y < p->height; ++y) {
      const uint8_t *act = p->mem.active + (uint32_t)y * p->row_bytes;
      uint32_t d = 0U;
      uint16_t bx = 0U;
      while (bx + 4U <= p->row_bytes) {
        uint32_t word;
        memcpy(&word, act + bx, sizeof(word));
        if (word != 0U) {
          d += (unsigned)__builtin_popcount(word);
        }
        bx = (uint16_t)(bx + 4U);
      }
      for (; bx < p->row_bytes; ++bx) {
        if (act[bx] != 0U) {
          d += (unsigned)__builtin_popcount(act[bx]);
        }
      }
      if (d != 0U) {
        if (first == p->height) {
          first = y;
        }
        last = y;
        total += d;
      }
    }
    *first_row = first;
    *last_row = last;
    return total;
  }

  if (p->mode == EPD_FAST_PLAN_MONO_FULL) {
    if (!follow) {
      if (p->mono_y0 <= p->mono_y1) {
        *first_row = p->mono_y0;
        *last_row = p->mono_y1;
        return p->pending;
      }
      *first_row = p->height;
      *last_row = 0U;
      return 0U;
    }
    if (p->mono_y0 <= p->mono_y1) {
      for (uint16_t y = p->mono_y0; y <= p->mono_y1; ++y) {
        if (!prv_mono_row_is_set(p, y)) {
          continue;
        }
        const uint32_t d = prv_emit_row_mono(p, y, true, nullptr, nullptr);
        if (d != 0U) {
          if (first == p->height) {
            first = y;
          }
          last = y;
          total += d;
        }
      }
    }
    *first_row = first;
    *last_row = last;
    return total;
  }

  for (uint16_t y = 0; y < p->height; ++y) {
    const uint32_t d = prv_emit_row_gray_full(p, y, follow, nullptr, nullptr);
    if (d != 0U) {
      if (first == p->height) {
        first = y;
      }
      last = y;
      total += d;
    }
  }
  *first_row = first;
  *last_row = last;
  return total;
}

void epd_fast_plan_emit_band(const struct epd_fast_plan *p, uint16_t y0, uint16_t rows, bool follow,
                             uint8_t *black_out, uint8_t *white_out) {
  for (uint16_t r = 0; r < rows && (uint32_t)y0 + r < p->height; ++r) {
    const uint16_t y = (uint16_t)(y0 + r);
    uint8_t *blk = black_out ? black_out + (uint32_t)r * p->row_bytes : nullptr;
    uint8_t *wht = white_out ? white_out + (uint32_t)r * p->row_bytes : nullptr;
    if (p->mode == EPD_FAST_PLAN_GRAY_FULL) {
      (void)prv_emit_row_gray_full(p, y, follow, blk, wht);
    } else if (p->mode == EPD_FAST_PLAN_GRAY_POOL) {
      (void)prv_emit_row_gray_pool(p, y, follow, blk, wht);
    } else if (p->mode == EPD_FAST_PLAN_MONO_TILED) {
      (void)prv_emit_row_mono_tiled(p, y, follow, blk, wht);
    } else {
      (void)prv_emit_row_mono(p, y, follow, blk, wht);
    }
  }
}

// The reader uses aligned count planes and no follow scan. Decrement 32
// independent counters at once, writing only the planes reached by a borrow.
static unsigned prv_commit_mono_words(uint8_t *counts, unsigned plane_size, unsigned bytes,
                                      bool use_p3, uint32_t *any_c3) {
  uint8_t *planes[4] = {
    __builtin_assume_aligned(counts, 4),
    __builtin_assume_aligned(counts + plane_size, 4),
    __builtin_assume_aligned(counts + 2 * plane_size, 4),
    __builtin_assume_aligned(counts + 3 * plane_size, 4),
  };
  unsigned remaining = 0;
  for (unsigned x = 0; x < bytes; x += 4) {
    uint32_t c0, c1, c2, c3 = 0;
    memcpy(&c0, planes[0] + x, 4);
    memcpy(&c1, planes[1] + x, 4);
    memcpy(&c2, planes[2] + x, 4);
    if (use_p3) {
      memcpy(&c3, planes[3] + x, 4);
    }
    const uint32_t upper = c1 | c2 | c3;
    const uint32_t active = c0 | upper;
    if (!active) {
      continue;
    }
    uint32_t borrow = active & ~c0;
    c0 ^= active;
    memcpy(planes[0] + x, &c0, 4);
    if (borrow) {
      c1 ^= borrow;
      memcpy(planes[1] + x, &c1, 4);
      borrow &= c1;
      if (borrow) {
        c2 ^= borrow;
        memcpy(planes[2] + x, &c2, 4);
        if (use_p3 && (borrow & c2)) {
          c3 ^= borrow & c2;
          memcpy(planes[3] + x, &c3, 4);
        }
      }
    }
    *any_c3 |= c3;
    // Only pixels whose old count exceeded one still need pulses.
    remaining += __builtin_popcount(upper);
  }
  return remaining;
}

void epd_fast_plan_commit(struct epd_fast_plan *p, bool had_primary_drive, bool did_follow) {
  if (!p->seeded) {
    return;
  }
  if (!had_primary_drive) {
    /* All-HOLD trailing scan finished cleanly. */
    p->hold_end_pending = false;
    if (p->mode == EPD_FAST_PLAN_GRAY_POOL && p->pending != 0U) {
      for (uint32_t tile = 0; tile < p->tiles; ++tile) {
        const uint8_t entry = p->mem.tile_map[tile];
        if (entry >= POOL_SPILL_TAG && (uint8_t)(entry & 0x0FU) <= 3U &&
            !prv_spill_tile_has_bw(p, tile)) {
          p->mem.tile_map[tile] = 0U;
          p->pending--;
        }
      }
    }
    return;
  }

  const uint16_t hold_mask = p->cfg.hold_mask;
  bool follow_drove_any = false;

  if (p->mode == EPD_FAST_PLAN_GRAY_FULL) {
    const uint32_t mono_bytes = (uint32_t)p->row_bytes * p->height;
    uint32_t byte = 0U;
    while (byte < mono_bytes) {
      if (byte + 4U <= mono_bytes) {
        uint32_t word;
        memcpy(&word, p->mem.active + byte, sizeof(word));
        if (word == 0U) {
          byte += 4U;
          continue;
        }
      }
      uint8_t active = p->mem.active[byte];
      uint8_t bits = active;
      while (bits != 0U) {
        const unsigned tz = (unsigned)__builtin_ctz(bits);
        const uint8_t bit = (uint8_t)(1U << tz);
        const uint32_t idx = byte * 8U + (7U - tz);
        epd_fast_pixel_t pix = p->mem.pixels[idx];
        bool dummy = false;
        if (did_follow && prv_pixel_drive(pix, hold_mask, true, &dummy)) {
          follow_drove_any = true;
        }
        epd_fast_history_t *hist = p->mem.history ? &p->mem.history[idx] : nullptr;
        prv_pixel_commit(&pix, hist, hold_mask, did_follow);
        p->mem.pixels[idx] = pix;
        if (pix.remaining == 0U) {
          active &= (uint8_t)~bit;
          p->pending--;
        }
        bits &= (uint8_t)~bit;
      }
      if (active != p->mem.active[byte]) {
        p->mem.active[byte] = active;
      }
      byte++;
    }
  } else if (p->mode == EPD_FAST_PLAN_GRAY_POOL) {
    for (uint32_t tile = 0; tile < p->tiles; ++tile) {
      const uint8_t entry = p->mem.tile_map[tile];
      if (entry == 0U) {
        continue;
      }
      if (entry >= POOL_SPILL_TAG) {
        uint8_t rem = (uint8_t)(entry & 0x0FU);
        const bool has_bw = prv_spill_tile_has_bw(p, tile);
        const uint8_t step = (did_follow && rem > 1U && has_bw) ? 2U : 1U;
        if (step == 2U) {
          follow_drove_any = true;
        }
        rem = (rem > step) ? (uint8_t)(rem - step) : 0U;
        if (rem == 0U || (rem <= 3U && !has_bw)) {
          p->mem.tile_map[tile] = 0U;
          p->pending--;
        } else {
          p->mem.tile_map[tile] = (uint8_t)(POOL_SPILL_TAG | rem);
        }
        continue;
      }
      if (entry >= POOL_REFINE_TAG) {
        uint8_t rem = (uint8_t)(entry & 0x0FU);
        rem = (rem > 1U) ? (uint8_t)(rem - 1U) : 0U;
        if (rem == 0U) {
          p->mem.tile_map[tile] = 0U;
          p->pending--;
        } else {
          p->mem.tile_map[tile] = (uint8_t)(POOL_REFINE_TAG | rem);
        }
        continue;
      }
      epd_fast_pixel_t *pix = prv_pool_slot(p, entry);
      bool any_left = false;
      for (unsigned k = 0; k < EPD_FAST_POOL_TILE_PX; ++k) {
        if (pix[k].remaining == 0U) {
          continue;
        }
        bool dummy = false;
        if (did_follow && prv_pixel_drive(pix[k], hold_mask, true, &dummy)) {
          follow_drove_any = true;
        }
        prv_pixel_commit(&pix[k], nullptr, hold_mask, did_follow);
        if (pix[k].remaining == 0U) {
          p->pending--;
        } else {
          any_left = true;
        }
      }
      if (!any_left) {
        prv_pool_free_tile(p, tile, entry);
      }
    }
  } else if (p->mode == EPD_FAST_PLAN_MONO_TILED) {
    const bool allow_follow = (hold_mask & ((1U << 3) | (1U << 12))) == 0U;
    for (uint16_t ty = 0; ty < p->tile_h; ++ty) {
      const uint16_t y0 = (uint16_t)(ty * EPD_FAST_POOL_TILE_H);
      const uint32_t tile_row_base = (uint32_t)ty * p->tile_w;
      const bool even_base = (tile_row_base & 1U) == 0U;
      uint16_t tx = 0U;
      if (even_base) {
        const uint8_t *tmap = p->mem.tile_map + (tile_row_base >> 1);
        while (tx + 2U <= p->tile_w) {
          if (tmap[tx >> 1] == 0U) {
            tx = (uint16_t)(tx + 2U);
            continue;
          }
          for (unsigned k = 0U; k < 2U; ++k, ++tx) {
            const uint32_t tile = tile_row_base + tx;
            uint8_t rem = prv_tiled_get_rem(p, tile);
            if (rem == 0U) {
              continue;
            }
            const uint8_t step = (did_follow && allow_follow && rem > 1U) ? 2U : 1U;
            if (step == 2U) {
              follow_drove_any = true;
            }
            rem = (rem > step) ? (uint8_t)(rem - step) : 0U;
            prv_tiled_set_rem(p, tile, rem);
            if (rem == 0U) {
              p->pending--;
              for (uint16_t ry = 0; ry < EPD_FAST_POOL_TILE_H && (uint32_t)y0 + ry < p->height;
                   ++ry) {
                p->mem.active[(uint32_t)(y0 + ry) * p->row_bytes + tx] = 0U;
              }
            }
          }
        }
      }
      for (; tx < p->tile_w; ++tx) {
        const uint32_t tile = tile_row_base + tx;
        uint8_t rem = prv_tiled_get_rem(p, tile);
        if (rem == 0U) {
          continue;
        }
        const uint8_t step = (did_follow && allow_follow && rem > 1U) ? 2U : 1U;
        if (step == 2U) {
          follow_drove_any = true;
        }
        rem = (rem > step) ? (uint8_t)(rem - step) : 0U;
        prv_tiled_set_rem(p, tile, rem);
        if (rem == 0U) {
          p->pending--;
          for (uint16_t ry = 0; ry < EPD_FAST_POOL_TILE_H && (uint32_t)y0 + ry < p->height; ++ry) {
            p->mem.active[(uint32_t)(y0 + ry) * p->row_bytes + tx] = 0U;
          }
        }
      }
    }
  } else if (!p->mono_multi_pulse) {
    // The next submit overwrites every byte of a newly active row.
    memset(p->mono_row_active, 0, sizeof(p->mono_row_active));
    p->pending = 0;
    p->mono_y0 = p->height;
    p->mono_y1 = 0;
  } else {
    /* EPD_FAST_PLAN_MONO_FULL: 32-pixel word bit-sliced decrement across active rows only. */
    const uint32_t plane_sz = (uint32_t)p->row_bytes * p->height;
    const bool use_p3 = p->mono_plane3_used;
    const bool allow_w_follow = (hold_mask & (1U << 3)) == 0U;
    const bool allow_b_follow = (hold_mask & (1U << 12)) == 0U;
    uint32_t new_pending = 0U;
    uint32_t any_c3 = 0U;
    uint16_t new_y0 = p->height;
    uint16_t new_y1 = 0U;
    if (p->mono_y0 <= p->mono_y1) {
      for (uint16_t y = p->mono_y0; y <= p->mono_y1; ++y) {
        if (!prv_mono_row_is_set(p, y)) {
          continue;
        }
        const uint32_t row_off = (uint32_t)y * p->row_bytes;
        uint8_t *p0 = p->mem.mono_counts + row_off;
        uint8_t *p1 = p0 + plane_sz;
        uint8_t *p2 = p1 + plane_sz;
        uint8_t *p3 = p2 + plane_sz;
        const uint8_t *tgt = p->mem.target + row_off;
        uint32_t row_rem = 0U;
        uint16_t bx = 0U;
        if (!did_follow && (((uintptr_t)p0 | p->row_bytes) & 3U) == 0) {
          row_rem = prv_commit_mono_words(p0, plane_sz, p->row_bytes, use_p3, &any_c3);
          bx = p->row_bytes;
        }
        while (bx + 4U <= p->row_bytes) {
          uint32_t c0, c1, c2, c3 = 0U;
          memcpy(&c0, p0 + bx, sizeof(c0));
          memcpy(&c1, p1 + bx, sizeof(c1));
          memcpy(&c2, p2 + bx, sizeof(c2));
          if (use_p3) {
            memcpy(&c3, p3 + bx, sizeof(c3));
          }
          const uint32_t active = c0 | c1 | c2 | c3;
          if (active == 0U) {
            bx = (uint16_t)(bx + 4U);
            continue;
          }
          uint32_t borrow = active;
          uint32_t o0 = c0;
          c0 ^= borrow;
          borrow &= ~o0;
          uint32_t o1 = c1;
          c1 ^= borrow;
          borrow &= ~o1;
          uint32_t o2 = c2;
          c2 ^= borrow;
          if (use_p3) {
            borrow &= ~o2;
            c3 ^= borrow;
          }

          if (did_follow) {
            uint32_t t;
            memcpy(&t, tgt + bx, sizeof(t));
            const uint32_t eligible = (allow_w_follow ? t : 0U) | (allow_b_follow ? ~t : 0U);
            uint32_t f_borrow = (c0 | c1 | c2 | c3) & eligible;
            if (f_borrow != 0U) {
              follow_drove_any = true;
              o0 = c0;
              c0 ^= f_borrow;
              f_borrow &= ~o0;
              o1 = c1;
              c1 ^= f_borrow;
              f_borrow &= ~o1;
              o2 = c2;
              c2 ^= f_borrow;
              if (use_p3) {
                f_borrow &= ~o2;
                c3 ^= f_borrow;
              }
            }
          }
          memcpy(p0 + bx, &c0, sizeof(c0));
          memcpy(p1 + bx, &c1, sizeof(c1));
          memcpy(p2 + bx, &c2, sizeof(c2));
          if (use_p3) {
            memcpy(p3 + bx, &c3, sizeof(c3));
            any_c3 |= c3;
          }
          const uint32_t rem = c0 | c1 | c2 | c3;
          if (rem != 0U) {
            row_rem += (unsigned)__builtin_popcount(rem);
          }
          bx = (uint16_t)(bx + 4U);
        }
        for (; bx < p->row_bytes; ++bx) {
          uint8_t c0 = p0[bx];
          uint8_t c1 = p1[bx];
          uint8_t c2 = p2[bx];
          uint8_t c3 = use_p3 ? p3[bx] : 0U;
          const uint8_t active = (uint8_t)(c0 | c1 | c2 | c3);
          if (active == 0U) {
            continue;
          }
          uint8_t borrow = active;
          uint8_t o0 = c0;
          c0 ^= borrow;
          borrow &= (uint8_t)~o0;
          uint8_t o1 = c1;
          c1 ^= borrow;
          borrow &= (uint8_t)~o1;
          uint8_t o2 = c2;
          c2 ^= borrow;
          if (use_p3) {
            borrow &= (uint8_t)~o2;
            c3 ^= borrow;
          }

          if (did_follow) {
            const uint8_t t = tgt[bx];
            const uint8_t eligible =
                (uint8_t)((allow_w_follow ? t : 0U) | (allow_b_follow ? (uint8_t)~t : 0U));
            uint8_t f_borrow = (uint8_t)((c0 | c1 | c2 | c3) & eligible);
            if (f_borrow != 0U) {
              follow_drove_any = true;
              o0 = c0;
              c0 ^= f_borrow;
              f_borrow &= (uint8_t)~o0;
              o1 = c1;
              c1 ^= f_borrow;
              f_borrow &= (uint8_t)~o1;
              o2 = c2;
              c2 ^= f_borrow;
              if (use_p3) {
                f_borrow &= (uint8_t)~o2;
                c3 ^= f_borrow;
              }
            }
          }
          p0[bx] = c0;
          p1[bx] = c1;
          p2[bx] = c2;
          if (use_p3) {
            p3[bx] = c3;
            any_c3 |= c3;
          }
          const uint8_t rem = (uint8_t)(c0 | c1 | c2 | c3);
          if (rem != 0U) {
            row_rem += (unsigned)__builtin_popcount(rem);
          }
        }
        if (row_rem != 0U) {
          if (new_y0 == p->height) {
            new_y0 = y;
          }
          new_y1 = y;
          new_pending += row_rem;
        } else {
          prv_mono_row_clear(p, y);
        }
      }
    }
    if (!new_pending) {
      p->mono_multi_pulse = p->height > EPD_FAST_MONO_ROW_BITS;
    }
    if (use_p3 && any_c3 == 0U) {
      p->mono_plane3_used = false;
    }
    p->mono_y0 = new_y0;
    p->mono_y1 = new_y1;
    p->pending = new_pending;
  }

  /* Match InkBoy fast_display.c: need a trailing all-HOLD scan unless follow-up already sent 0/0
   * or the controller automatically grounds rails after BUSY. */
  p->hold_end_pending = !p->cfg.no_trailing_hold && (!did_follow || follow_drove_any);
}

void epd_fast_plan_emit_binary_band(const struct epd_fast_plan *p, uint16_t y0, uint16_t rows,
                                    uint8_t *binary_out) {
  if (p->mode == EPD_FAST_PLAN_MONO_FULL || p->mode == EPD_FAST_PLAN_MONO_TILED) {
    for (uint16_t r = 0; r < rows && (uint32_t)y0 + r < p->height; ++r) {
      memcpy(binary_out + (uint32_t)r * p->row_bytes,
             p->mem.target + (uint32_t)(y0 + r) * p->row_bytes, p->row_bytes);
    }
    return;
  }
  const uint32_t row_2bpp = (uint32_t)p->width / 4U;
  for (uint16_t r = 0; r < rows && (uint32_t)y0 + r < p->height; ++r) {
    const uint8_t *src = p->mem.target + (uint32_t)(y0 + r) * row_2bpp;
    uint8_t *dst = binary_out + (uint32_t)r * p->row_bytes;
    for (uint16_t bx = 0; bx < p->row_bytes; ++bx) {
      const uint8_t a = src[bx * 2U];
      const uint8_t b = src[bx * 2U + 1U];
      dst[bx] = (uint8_t)((s_spill_lut[a] & 0xF0U) | (s_spill_lut[b] >> 4));
    }
  }
}

void epd_fast_plan_export_binary(const struct epd_fast_plan *p, uint8_t *binary_1bpp) {
  epd_fast_plan_emit_binary_band(p, 0U, p->height, binary_1bpp);
}

void epd_fast_plan_store_row_2bpp(struct epd_fast_plan *p, uint16_t y, const uint8_t *row_2bpp) {
  if (y >= p->height) {
    return;
  }
  if (p->mode == EPD_FAST_PLAN_MONO_FULL || p->mode == EPD_FAST_PLAN_MONO_TILED) {
    uint8_t *dst = p->mem.target + (uint32_t)y * p->row_bytes;
    for (uint16_t bx = 0; bx < p->row_bytes; ++bx) {
      const uint8_t a = row_2bpp[bx * 2U];
      const uint8_t b = row_2bpp[bx * 2U + 1U];
      dst[bx] = (uint8_t)((s_spill_lut[a] & 0xF0U) | (s_spill_lut[b] >> 4));
    }
    return;
  }
  const uint32_t row_stride = (uint32_t)p->width / 4U;
  memcpy(p->mem.target + (uint32_t)y * row_stride, row_2bpp, row_stride);
}

void epd_fast_plan_store_row_1bpp(struct epd_fast_plan *p, uint16_t y, const uint8_t *row_1bpp) {
  if (y >= p->height) {
    return;
  }
  if (p->mode == EPD_FAST_PLAN_MONO_FULL || p->mode == EPD_FAST_PLAN_MONO_TILED) {
    memcpy(p->mem.target + (uint32_t)y * p->row_bytes, row_1bpp, p->row_bytes);
    return;
  }
  const uint32_t row_stride = (uint32_t)p->width / 4U;
  uint8_t *dst = p->mem.target + (uint32_t)y * row_stride;
  epd_fast_plan_expand_row(row_1bpp, dst, p->row_bytes);
}

void epd_fast_plan_store_row_argb2222(struct epd_fast_plan *p, uint16_t y, const uint8_t *argb_row,
                                      bool flip_x) {
  if (y >= p->height) {
    return;
  }
  if (p->mode == EPD_FAST_PLAN_MONO_TILED || p->mode == EPD_FAST_PLAN_MONO_FULL) {
    epd_fast_plan_argb2222_row_to_1bpp(argb_row, p->width, y, flip_x,
                                       p->mem.target + (uint32_t)y * p->row_bytes);
    return;
  }
  uint8_t row_2bpp[256];
  const uint16_t row_stride = (uint16_t)(p->width / 4U);
  if (row_stride > sizeof(row_2bpp)) {
    return;
  }
  if (!flip_x) {
    for (uint16_t g = 0; g < row_stride; ++g) {
      const uint8_t *q = argb_row + g * 4U;
      uint32_t word;
      memcpy(&word, q, sizeof(word));
      if (word == 0xFFFFFFFFU) {
        row_2bpp[g] = 0xFFU;
      } else if (word == 0xC0C0C0C0U) {
        row_2bpp[g] = 0x00U;
      } else {
        row_2bpp[g] =
            (uint8_t)(s_rgb64_shade[q[0] & 0x3FU] | (s_rgb64_shade[q[1] & 0x3FU] << 2) |
                      (s_rgb64_shade[q[2] & 0x3FU] << 4) | (s_rgb64_shade[q[3] & 0x3FU] << 6));
      }
    }
  } else {
    for (uint16_t g = 0; g < row_stride; ++g) {
      const uint16_t rx = (uint16_t)(p->width - 1U - g * 4U);
      row_2bpp[g] = (uint8_t)(s_rgb64_shade[argb_row[rx] & 0x3FU] |
                              (s_rgb64_shade[argb_row[rx - 1U] & 0x3FU] << 2) |
                              (s_rgb64_shade[argb_row[rx - 2U] & 0x3FU] << 4) |
                              (s_rgb64_shade[argb_row[rx - 3U] & 0x3FU] << 6));
    }
  }
  epd_fast_plan_store_row_2bpp(p, y, row_2bpp);
}

void epd_fast_plan_seed_from_target(struct epd_fast_plan *p) {
  const uint32_t mono_bytes = (uint32_t)p->row_bytes * p->height;
  p->pending = 0U;
  p->hold_end_pending = false;

  if (p->mode == EPD_FAST_PLAN_MONO_FULL) {
    memset(p->mem.mono_counts, 0, 4U * mono_bytes);
    memset(p->mono_row_active, 0, sizeof(p->mono_row_active));
    p->mono_y0 = p->height;
    p->mono_y1 = 0U;
    p->mono_plane3_used = false;
    p->mono_multi_pulse = p->height > EPD_FAST_MONO_ROW_BITS;
    p->seeded = true;
    return;
  }
  if (p->mode == EPD_FAST_PLAN_MONO_TILED) {
    memset(p->mem.active, 0, mono_bytes);
    memset(p->mem.tile_map, 0, (p->tiles + 1U) / 2U);
    p->seeded = true;
    return;
  }

  const uint32_t row_2bpp = (uint32_t)p->width / 4U;
  if (p->mode == EPD_FAST_PLAN_GRAY_FULL) {
    memset(p->mem.active, 0, mono_bytes);
    for (uint16_t y = 0; y < p->height; ++y) {
      const uint8_t *src = p->mem.target + (uint32_t)y * row_2bpp;
      const uint32_t row_px = (uint32_t)y * p->width;
      const uint32_t row_mask = (uint32_t)y * p->row_bytes;
      for (uint16_t x = 0; x < p->width; ++x) {
        const uint8_t target = (uint8_t)((src[x >> 2] >> ((x & 3U) * 2U)) & 3U);
        const uint8_t phys = target >= 2U ? 3U : 0U;
        const uint32_t idx = row_px + x;
        epd_fast_pixel_t pix = {
          .level = (uint8_t)(phys * 64U),
          .remaining = 0U,
          .target = phys,
          .source = phys,
        };
        if (p->mem.history != nullptr) {
          p->mem.history[idx] = (epd_fast_history_t){.origin = 4U};
        }
        if (target != phys) {
          prv_retarget(p, &pix, p->mem.history ? &p->mem.history[idx] : nullptr, target);
          if (pix.remaining != 0U) {
            p->mem.active[row_mask + (x >> 3)] |= (uint8_t)(0x80U >> (x & 7U));
            p->pending++;
          }
        }
        p->mem.pixels[idx] = pix;
      }
    }
    p->seeded = true;
    return;
  }

  /* EPD_FAST_PLAN_GRAY_POOL: reset pool, then queue only tiles containing D(1) or L(2). */
  memset(p->mem.tile_map, 0, p->tiles);
  for (uint8_t s = 0; s < p->pool_slots; ++s) {
    p->mem.pool_free[s] = (uint8_t)(p->pool_slots - 1U - s);
  }
  p->slots_free = p->pool_slots;
  p->seeded = true;

  for (uint16_t ty = 0; ty < p->tile_h; ++ty) {
    const uint16_t y0 = (uint16_t)(ty * EPD_FAST_POOL_TILE_H);
    for (uint16_t tx = 0; tx < p->tile_w; ++tx) {
      bool has_gray = false;
      for (unsigned ry = 0; ry < EPD_FAST_POOL_TILE_H && !has_gray; ++ry) {
        const uint16_t y = (uint16_t)(y0 + ry);
        if (y >= p->height) {
          break;
        }
        const uint8_t *src = p->mem.target + (uint32_t)y * row_2bpp + tx * 2U;
        const uint16_t packed2 = (uint16_t)src[0] | ((uint16_t)src[1] << 8);
        for (unsigned rx = 0; rx < EPD_FAST_POOL_TILE_W; ++rx) {
          const uint8_t s = (uint8_t)((packed2 >> (rx * 2U)) & 3U);
          if (s == 1U || s == 2U) {
            has_gray = true;
            break;
          }
        }
      }
      if (!has_gray) {
        continue;
      }
      const uint8_t entry = prv_pool_alloc_tile(p, tx, ty);
      if (entry >= POOL_SPILL_TAG) {
        /* Spilled post-clean tile refines only L(2) Black and D(1) White for 2 PAIR HOLD pulses. */
        p->mem.tile_map[(uint32_t)ty * p->tile_w + tx] = (uint8_t)(POOL_REFINE_TAG | 2U);
        continue;
      }
      epd_fast_pixel_t *pix = prv_pool_slot(p, entry);
      for (unsigned ry = 0; ry < EPD_FAST_POOL_TILE_H; ++ry) {
        const uint16_t y = (uint16_t)(y0 + ry);
        if (y >= p->height) {
          continue;
        }
        const uint8_t *src = p->mem.target + (uint32_t)y * row_2bpp + tx * 2U;
        const uint16_t packed2 = (uint16_t)src[0] | ((uint16_t)src[1] << 8);
        for (unsigned rx = 0; rx < EPD_FAST_POOL_TILE_W; ++rx) {
          const uint8_t target = (uint8_t)((packed2 >> (rx * 2U)) & 3U);
          const uint8_t phys = target >= 2U ? 3U : 0U;
          epd_fast_pixel_t *vp = &pix[ry * EPD_FAST_POOL_TILE_W + rx];
          *vp = (epd_fast_pixel_t){
            .level = (uint8_t)(phys * 64U),
            .remaining = 0U,
            .target = phys,
            .source = phys,
          };
          if (target != phys) {
            prv_retarget(p, vp, nullptr, target);
            if (vp->remaining != 0U) {
              p->pending++;
            }
          }
        }
      }
    }
  }
}
