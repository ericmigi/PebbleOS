/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * InkBoy-derived per-pixel optical drive planner for e-paper displays.
 *
 * Produces explicit (black_mask, white_mask) drive planes and optional immediate
 * PAIR HOLD follow-up masks (0/0 = hold 0 V, 1/0 = pulse black, 0/1 = pulse white)
 * so any Solomon SSD16xx or UltraChip UC81xx controller can run 1-frame high-FR
 * scans without reloading LUTs or re-uploading unchanged rows.
 *
 * Caller supplies all buffers; no dynamic allocation happens here.
 *
 * Shade encoding matches InkBoy gray_plan:
 *   0 = Black (K), 1 = Dark gray (D), 2 = Light gray (L), 3 = White (W).
 */

#define EPD_FAST_DOSE_MAX     12U
#define EPD_FAST_HOLD_DIAG    0x8421U
#define EPD_FAST_HOLD_ALL     0xFFFFU
#define EPD_FAST_HOLD_DEFAULT 0xC667U

#define EPD_FAST_POOL_TILE_W    8U
#define EPD_FAST_POOL_TILE_H    4U
#define EPD_FAST_POOL_TILE_PX   (EPD_FAST_POOL_TILE_W * EPD_FAST_POOL_TILE_H)
#define EPD_FAST_POOL_MAX       223U
#define EPD_FAST_MONO_ROW_BITS  800U
#define EPD_FAST_MONO_ROW_WORDS ((EPD_FAST_MONO_ROW_BITS + 31U) / 32U)

enum epd_fast_plan_mode {
  /* Full 4-shade per-pixel optical state (2 B/px) + optional 1 B/px history. */
  EPD_FAST_PLAN_GRAY_FULL = 0,
  /* 4-shade active 8x4 tile pool (64 B/slot) + 2bpp settled plane (0.25 B/px). */
  EPD_FAST_PLAN_GRAY_POOL = 1,
  /* 1-bit bit-sliced 4-bit per-pixel counters (0.625 B/px). */
  EPD_FAST_PLAN_MONO_FULL = 2,
  /* 1-bit per-pixel target + per-pixel active mask + packed 4-bit 8x4 tile timers (0.265 B/px). */
  EPD_FAST_PLAN_MONO_TILED = 3,
};

struct epd_fast_gray_config {
  /* Pulses per (source_shade, target_shade) transition, 0 on diagonal, 1..12 off-diagonal. */
  uint8_t dose[4][4];
  /* Bit (source * 4 + target): 1 = immediate PAIR HOLD after primary pulse; 0 = double-drive. */
  uint16_t hold_mask;
  /* Retarget gain percent for interrupted pixels (50..150, default 100). */
  uint8_t retarget_percent;
  /* Optical history mode: bit 0 = completed L>K>L return (-1), bit 1 = interrupted reversal (150%).
   */
  uint8_t history_mode;
  /* Enable immediate follow-up PAIR HOLD scan after each primary drive scan. */
  bool pair_hold;
  /* Skip trailing all-HOLD scan on controllers that automatically ground rails after BUSY. */
  bool no_trailing_hold;
  /* Mono-mode parameters (used in EPD_FAST_PLAN_MONO_FULL and EPD_FAST_PLAN_MONO_TILED). */
  uint8_t mono_black_pulses;
  uint8_t mono_white_pulses;
  uint8_t video_pulses; // Optional split drive for continuous video.
};

#define EPD_FAST_GRAY_CONFIG_DEFAULT                                  \
  ((struct epd_fast_gray_config){                                     \
    .dose = {{0, 2, 4, 7}, {4, 0, 1, 6}, {4, 1, 0, 5}, {7, 3, 2, 0}}, \
    .hold_mask = EPD_FAST_HOLD_DEFAULT,                               \
    .retarget_percent = 100U,                                         \
    .history_mode = 3U,                                               \
    .pair_hold = true,                                                \
    .mono_black_pulses = 7U,                                          \
    .mono_white_pulses = 7U,                                          \
  })

/* Exact InkBoy 2-byte per-pixel optical state (level: 0..192, 64 per shade). */
typedef union {
  struct {
    uint8_t level;
    uint8_t remaining : 4;
    uint8_t target : 2;
    uint8_t source : 2;
  };
  uint16_t packed;
} epd_fast_pixel_t;

/* Compact 1-byte per-pixel optical provenance (origin=4 means clean/unclassified). */
typedef struct {
  uint8_t origin : 3;
  uint8_t darken : 1;
  uint8_t steps : 4;
} epd_fast_history_t;

/* Buffer sizing helpers (width must be a multiple of 8). */
#define EPD_FAST_ROW_BYTES(w)         ((uint32_t)(w) / 8U)
#define EPD_FAST_MONO_BYTES(w, h)     (EPD_FAST_ROW_BYTES(w) * (uint32_t)(h))
#define EPD_FAST_GRAY2BPP_BYTES(w, h) (((uint32_t)(w) / 4U) * (uint32_t)(h))
#define EPD_FAST_POOL_TILE_COLS(w)    ((uint32_t)(w) / EPD_FAST_POOL_TILE_W)
#define EPD_FAST_POOL_TILE_ROWS(h) \
  (((uint32_t)(h) + EPD_FAST_POOL_TILE_H - 1U) / EPD_FAST_POOL_TILE_H)
#define EPD_FAST_POOL_TILES(w, h)      (EPD_FAST_POOL_TILE_COLS(w) * EPD_FAST_POOL_TILE_ROWS(h))
#define EPD_FAST_POOL_PIXELS(slots)    ((uint32_t)(slots) * EPD_FAST_POOL_TILE_PX)
#define EPD_FAST_TILED_REM_BYTES(w, h) ((EPD_FAST_POOL_TILES(w, h) + 1U) / 2U)

struct epd_fast_plan_buffers {
  /*
   * GRAY_FULL / GRAY_POOL: 2bpp target/settled buffer (EPD_FAST_GRAY2BPP_BYTES).
   * MONO_FULL / MONO_TILED: 1bpp target buffer (EPD_FAST_MONO_BYTES).
   */
  uint8_t *target;
  /* GRAY_FULL: W * H pixels. GRAY_POOL: slots * 32 pixels. MONO_*: unused. */
  epd_fast_pixel_t *pixels;
  /* GRAY_FULL / MONO_TILED: active bitmask (EPD_FAST_MONO_BYTES). Unused otherwise. */
  uint8_t *active;
  /* GRAY_FULL optional: W * H bytes of optical history. */
  epd_fast_history_t *history;
  /*
   * GRAY_POOL: tile_map (EPD_FAST_POOL_TILES bytes) and free-slot stack (pool_slots bytes).
   * MONO_TILED: tile_map holds packed 4-bit tile countdowns (EPD_FAST_TILED_REM_BYTES bytes).
   */
  uint8_t *tile_map;
  uint8_t *pool_free;
  /* MONO_FULL: 4 bit-planes of 4-bit per-pixel counters (4 * EPD_FAST_MONO_BYTES). */
  uint8_t *mono_counts;
};

struct epd_fast_plan_stats {
  uint32_t retargets;
  uint32_t history_returns;
  uint32_t history_reversals;
  uint32_t pool_spills;
  uint32_t peak_pool_used;
};

struct epd_fast_plan {
  enum epd_fast_plan_mode mode;
  uint16_t width;
  uint16_t height;
  uint16_t row_bytes;
  uint16_t tile_w;
  uint16_t tile_h;
  uint32_t tiles;
  uint8_t pool_slots;
  uint8_t slots_free;
  uint16_t mono_y0;
  uint16_t mono_y1;
  uint32_t mono_row_active[EPD_FAST_MONO_ROW_WORDS];
  bool mono_plane3_used;
  bool mono_multi_pulse;
  bool scrolling;
  uint32_t pending;
  bool hold_end_pending;
  bool seeded;
  struct epd_fast_gray_config cfg;
  struct epd_fast_plan_buffers mem;
  struct epd_fast_plan_stats stats;
};

/* Quantize Pebble ARGB2222 (AARRGGBB) to 4-shade optical level (0=K, 1=D, 2=L, 3=W). */
static inline uint8_t epd_fast_argb2222_to_shade(uint8_t px) {
  const unsigned luma = 54U * ((px >> 4) & 3U) + 183U * ((px >> 2) & 3U) + 19U * (px & 3U);
  if (luma < 144U) {
    return 0U;
  }
  if (luma < 384U) {
    return 1U;
  }
  if (luma < 624U) {
    return 2U;
  }
  return 3U;
}

static inline uint8_t epd_fast_2bpp_get(const uint8_t *buf, uint32_t stride, uint16_t x,
                                        uint16_t y) {
  return (uint8_t)((buf[(uint32_t)y * stride + (x >> 2)] >> ((x & 3U) * 2U)) & 3U);
}

static inline void epd_fast_2bpp_set(uint8_t *buf, uint32_t stride, uint16_t x, uint16_t y,
                                     uint8_t shade) {
  uint8_t *p = &buf[(uint32_t)y * stride + (x >> 2)];
  const unsigned shift = (x & 3U) * 2U;
  *p = (uint8_t)((*p & ~(3U << shift)) | ((shade & 3U) << shift));
}

bool epd_fast_gray_config_valid(const struct epd_fast_gray_config *cfg);

/* Initialize planner with caller-supplied buffers. Returns false if invalid. */
bool epd_fast_plan_init(struct epd_fast_plan *p, enum epd_fast_plan_mode mode, uint16_t width,
                        uint16_t height, uint8_t pool_slots, const struct epd_fast_gray_config *cfg,
                        const struct epd_fast_plan_buffers *mem);

/*
 * Seed optical state from a clean binary full refresh (1bpp MSB-left, 1=White, 0=Black).
 * Sets all pixels settled at K (0) or W (3) with zero pending pulses.
 */
void epd_fast_plan_seed_binary(struct epd_fast_plan *p, const uint8_t *binary_1bpp);

/*
 * Submit one row of 2bpp target shades (width/4 bytes, leftmost in bits 1:0, 0=K..3=W).
 * In MONO_FULL mode, shades >= 2 map to White and < 2 to Black.
 * Returns number of pixels that changed target in this row.
 */
uint32_t epd_fast_plan_submit_row_2bpp(struct epd_fast_plan *p, uint16_t y,
                                       const uint8_t *row_2bpp);

/*
 * Submit one row of 1bpp target pixels (width/8 bytes, MSB-left, 1=White, 0=Black).
 * In 4-shade modes, 1 maps to W (3) and 0 maps to K (0).
 * Returns number of pixels that changed target in this row.
 */
uint32_t epd_fast_plan_submit_row_1bpp(struct epd_fast_plan *p, uint16_t y,
                                       const uint8_t *row_1bpp);

/*
 * Submit one row of Pebble ARGB2222 pixels (width bytes), optional 180-degree rotation.
 * Returns number of pixels that changed target in this row.
 */
uint32_t epd_fast_plan_submit_row_argb2222(struct epd_fast_plan *p, uint16_t y,
                                           const uint8_t *argb_row, bool flip_x);

/* True when any pixel still needs pulses or a trailing HOLD scan is due. */
static inline bool epd_fast_plan_busy(const struct epd_fast_plan *p) {
  return p->seeded && (p->pending != 0U || p->hold_end_pending);
}

/* Fast O(1) check whether any MONO_FULL row in [y0 .. y0 + rows - 1] has active counters. */
static inline bool epd_fast_plan_mono_band_active(const struct epd_fast_plan *p, uint16_t y0,
                                                  uint16_t rows) {
  if (rows == 0U) {
    return false;
  }
  if (p->mode != EPD_FAST_PLAN_MONO_FULL) {
    return true;
  }
  const uint16_t y1 = (uint16_t)(y0 + rows - 1U);
  if (p->mono_y0 > p->mono_y1 || y1 < p->mono_y0 || y0 > p->mono_y1) {
    return false;
  }
  const uint16_t lo = y0 > p->mono_y0 ? y0 : p->mono_y0;
  const uint16_t hi = y1 < p->mono_y1 ? y1 : p->mono_y1;
  if (hi >= EPD_FAST_MONO_ROW_BITS) {
    return true;
  }
  const unsigned w0 = lo >> 5;
  const unsigned w1 = hi >> 5;
  for (unsigned w = w0; w <= w1; ++w) {
    uint32_t mask = 0xFFFFFFFFU;
    if (w == w0) {
      mask &= 0xFFFFFFFFU << (lo & 31U);
    }
    if (w == w1 && (hi & 31U) < 31U) {
      mask &= (1U << ((hi & 31U) + 1U)) - 1U;
    }
    if ((p->mono_row_active[w] & mask) != 0U) {
      return true;
    }
  }
  return false;
}

/*
 * Compute inclusive [first_row .. last_row] containing active driving pixels for primary
 * or follow-up (PAIR HOLD) pass. Returns count of pixels that will be driven in this pass
 * (0 means an all-HOLD scan, with first_row = height, last_row = 0).
 */
uint32_t epd_fast_plan_scan_bounds(const struct epd_fast_plan *p, bool follow, uint16_t *first_row,
                                   uint16_t *last_row);

/*
 * Emit drive masks for rows [y0 .. y0 + rows - 1] into black_out / white_out
 * (each rows * row_bytes bytes, MSB-left). Any buffer pointer may be NULL if only
 * one plane is being uploaded.
 */
void epd_fast_plan_emit_band(const struct epd_fast_plan *p, uint16_t y0, uint16_t rows, bool follow,
                             uint8_t *black_out, uint8_t *white_out);

/*
 * Commit delivered pulses after a scan (and optional immediate follow-up scan) completed.
 * `had_primary_drive`: primary scan drove >= 1 pixel.
 * `did_follow`: immediate PAIR HOLD follow-up scan ran right after primary.
 */
void epd_fast_plan_commit(struct epd_fast_plan *p, bool had_primary_drive, bool did_follow);

/* Collapse a seeded GRAY_FULL target for motion. Both buffer sets must be present. */
void epd_fast_plan_begin_motion(struct epd_fast_plan *p);

/* OR single-pulse changes into a persistent full-frame 1bpp mask before committing a scan.
 * Write the current band's changed columns to a row_bytes scratch buffer.
 * False means the caller must fall back to a full optical settle. */
bool epd_fast_plan_track_motion_band(const struct epd_fast_plan *p, uint16_t first, uint16_t rows,
                                     uint8_t *driven, uint8_t *columns);

/* Convert current target plane to 1bpp MSB-left binary frame (for full_clean). */
void epd_fast_plan_export_binary(const struct epd_fast_plan *p, uint8_t *binary_1bpp);

/*
 * Emit rows [y0 .. y0 + rows - 1] of the current target plane as 1bpp MSB-left binary
 * (1 = shade >= 2 White, 0 = shade < 2 Black) so full_clean can stream without a full
 * binary frame buffer.
 */
void epd_fast_plan_emit_binary_band(const struct epd_fast_plan *p, uint16_t y0, uint16_t rows,
                                    uint8_t *binary_out);

/*
 * Write one row of target shades directly into p->mem.target without touching optical state
 * (used right before full_clean + epd_fast_plan_seed_from_target).
 */
void epd_fast_plan_store_row_argb2222(struct epd_fast_plan *p, uint16_t y, const uint8_t *argb_row,
                                      bool flip_x);
void epd_fast_plan_expand_row(const uint8_t *row_1bpp, uint8_t *row_2bpp, uint16_t bytes);
void epd_fast_plan_store_row_1bpp(struct epd_fast_plan *p, uint16_t y, const uint8_t *row_1bpp);
void epd_fast_plan_store_row_2bpp(struct epd_fast_plan *p, uint16_t y, const uint8_t *row_2bpp);

/* Convert one row of ARGB2222 pixels to 1bpp MSB-left via static 4x4 Bayer ordered dither. */
void epd_fast_plan_argb2222_row_to_1bpp(const uint8_t *argb_row, uint16_t width, uint16_t y,
                                        bool flip_x, uint8_t *out_1bpp);

/*
 * Seed optical state right after a full_clean binary refresh of p->mem.target:
 * every pixel starts physically settled at K(0) or W(192) matching (target >= 2),
 * and any intermediate gray pixels (D=1 or L=2) are queued for 4-shade refinement.
 */
void epd_fast_plan_seed_from_target(struct epd_fast_plan *p);

#ifdef __cplusplus
}
#endif
