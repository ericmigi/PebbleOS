/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "ssd1677_fast.h"

#include <errno.h>

#if defined(CONFIG_DISPLAY_EPD_FAST) && \
    (defined(CONFIG_SOC_ESP32S3_PSRAM) || defined(CONFIG_DISPLAY_UC8279_SIM))
#define SSD1677_FAST_HAVE_PSRAM 1
#endif

#ifdef SSD1677_FAST_HAVE_PSRAM

#include "epd_fast.h"
#ifdef CONFIG_DISPLAY_UC8279_X4
#include "uc8279_fast_drive.h"
#include "uc8279_x4.h"
#endif

#include <string.h>

#include <pbl/kernel/delay.h>
#include <pbl/kernel/thread.h>
#include <pbl/logging/logging.h>
#include <pbl/system/psram.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

PBL_LOG_MODULE_DEFINE(ssd1677_fast, CONFIG_DRIVER_DISPLAY_LOG_LEVEL);

enum {
  FB_W = 480U,
  FB_H = 800U,
  FB_ROW_BYTES = FB_W / 8U,
  SCAN_W = 800U,
  SCAN_ROW_BYTES = SCAN_W / 8U,
  SCAN_H = 480U,
  PLANE_BYTES = SCAN_ROW_BYTES * SCAN_H,
  DIRTY_BANDS = 7U,
  BAND_MAX_COLS = 16U,
  BAND_MAX_ROWS = BAND_MAX_COLS * 8U,
  BAND_BYTES = BAND_MAX_ROWS * FB_ROW_BYTES, /* 7,680 B: holds any full vertical band */

  /* Solomon SSD1677 commands */
  SSD_GATE_VOLTAGE = 0x03U,
  SSD_SOURCE_VOLTAGE = 0x04U,
  SSD_TEMP_WRITE = 0x1AU,
  SSD_ACTIVATE = 0x20U,
  SSD_UPDATE_CTRL1 = 0x21U,
  SSD_UPDATE_CTRL2 = 0x22U,
  SSD_WRITE_RAM_BW = 0x24U,
  SSD_WRITE_RAM_RED = 0x26U,
  SSD_VCOM = 0x2CU,
  SSD_WRITE_LUT = 0x32U,
  SSD_BORDER = 0x3CU,
  SSD_LUT_LEN = 105U,

  /* UltraChip UC8279 / UC8179 commands */
  UC_PSR = 0x00U,
  UC_PWR = 0x01U,
  UC_POF = 0x02U,
  UC_PFS = 0x03U,
  UC_PON = 0x04U,
  UC_DTM1 = 0x10U,
  UC_DRF = 0x12U,
  UC_DTM2 = 0x13U,
  UC_LUT = 0x20U,
  UC_LUTOPT = 0x2AU,
  UC_PLL = 0x30U,
  UC_CDI = 0x50U,
  UC_VDCS = 0x82U,
  UC_PTL = 0x90U,
  UC_PTIN = 0x91U,
  UC_PTOUT = 0x92U,
  UC_CCSET = 0xE0U,
  UC_GATE_SCAN = 0xE1U,
  UC_TSSET = 0xE5U,
  UC_HIDDEN_GATES = 120U,
};

struct dirty_rect {
  bool dirty;
  uint16_t cy0;
  uint16_t cy1;
  uint16_t cxb0;
  uint16_t cxb1;
};

/*
 * Partition the 100 landscape columns (y=0..799) into 7 contiguous band buffers inside each 48 KB
 * PSRAM TX plane so Band 0 isolates the top-right FPS HUD (y=0..63), dirty uploads stay tight,
 * and every band fits in 7.5 KiB internal SRAM scratch without 100-byte strided PSRAM thrashing.
 */
static const struct {
  uint16_t cb0;
  uint16_t cols;
  uint32_t offset;
} s_bands[DIRTY_BANDS] = {
  {0U, 8U, 0U},
  {8U, 16U, 8U * SCAN_H},
  {24U, 16U, 24U * SCAN_H},
  {40U, 16U, 40U * SCAN_H},
  {56U, 16U, 56U * SCAN_H},
  {72U, 16U, 72U * SCAN_H},
  {88U, 12U, 88U * SCAN_H},
};

static struct epd_fast s_fast;
static uint8_t *s_tx_blk;
static uint8_t *s_tx_wht;
/* Internal SRAM scratch (15 KiB) for one full band emit/transpose and SPI strip staging. */
static alignas(4) uint8_t s_band_blk[BAND_BYTES];
static alignas(4) uint8_t s_band_wht[BAND_BYTES];
static struct dirty_rect s_cur_rect[DIRTY_BANDS][2];
static struct dirty_rect s_prev_rect[DIRTY_BANDS][2];
static uint16_t s_drv_cy0;
static uint16_t s_drv_cy1;
static bool s_tx_zeroed;
static bool s_ram_zeroed;
static bool s_scan_active;
#ifdef CONFIG_DISPLAY_UC8279_X4
static uint8_t *s_du_prev;
static uint8_t *s_du_binary;
#ifdef CONFIG_READER_GREY
static struct uc8279_fast_drive s_drive;
static bool s_scroll_seed, s_scroll_reverse, s_untracked_motion;
static uint8_t *s_driven;
static uint8_t s_fast_frames, s_fast_rate, s_loaded_frames;
#endif
static struct pbl_display_ssd1677_window s_du_win;
static size_t s_du_bytes;
static bool s_du_started;
static bool s_du_force_clear;
#endif
PBL_THREAD_STACK_DEFINE(s_fast_stack, 4096);

static inline void prv_rect_add(struct dirty_rect *r, uint16_t cy0, uint16_t cy1, uint16_t cb) {
  if (!r->dirty) {
    r->dirty = true;
    r->cy0 = cy0;
    r->cy1 = cy1;
    r->cxb0 = cb;
    r->cxb1 = cb;
  } else {
    if (cy0 < r->cy0) {
      r->cy0 = cy0;
    }
    if (cy1 > r->cy1) {
      r->cy1 = cy1;
    }
    if (cb < r->cxb0) {
      r->cxb0 = cb;
    }
    if (cb > r->cxb1) {
      r->cxb1 = cb;
    }
  }
}

static void prv_zero_band_rect(uint8_t *plane, unsigned band, const struct dirty_rect *r) {
  if (!r->dirty) {
    return;
  }
  const uint16_t stride = s_bands[band].cols;
  const uint16_t local_c0 = (uint16_t)(r->cxb0 - s_bands[band].cb0);
  const size_t w = (size_t)(r->cxb1 - r->cxb0 + 1U);
  uint8_t *base = plane + s_bands[band].offset;
  if (w == stride) {
    memset(base + (size_t)r->cy0 * stride, 0, (size_t)(r->cy1 - r->cy0 + 1U) * stride);
  } else {
    for (uint16_t cy = r->cy0; cy <= r->cy1; ++cy) {
      memset(base + (size_t)cy * stride + local_c0, 0, w);
    }
  }
}

static bool prv_buf_nonzero(const uint8_t *buf, size_t len) {
  size_t i = 0U;
  while (i + 4U <= len) {
    uint32_t w;
    memcpy(&w, buf + i, sizeof(w));
    if (w != 0U) {
      return true;
    }
    i += 4U;
  }
  for (; i < len; ++i) {
    if (buf[i] != 0U) {
      return true;
    }
  }
  return false;
}

/*
 * SWAR 8x8 bit transpose mapping 8 portrait rows (MSB-left, px = bx*8 + (7-b))
 * into 8 landscape gates (cy = (59-bx)*8 + b, cx = y_base + r at bit 7-r).
 */
static inline void prv_transpose_8x8(const uint8_t in[8], uint8_t out_rev[8]) {
  uint32_t hi = ((uint32_t)in[0] << 24) | ((uint32_t)in[1] << 16) | ((uint32_t)in[2] << 8) | in[3];
  uint32_t lo = ((uint32_t)in[4] << 24) | ((uint32_t)in[5] << 16) | ((uint32_t)in[6] << 8) | in[7];
  uint32_t t;
  t = (hi ^ (hi >> 7)) & 0x00AA00AAU;
  hi = hi ^ t ^ (t << 7);
  t = (hi ^ (hi >> 14)) & 0x0000CCCCU;
  hi = hi ^ t ^ (t << 14);
  t = (lo ^ (lo >> 7)) & 0x00AA00AAU;
  lo = lo ^ t ^ (t << 7);
  t = (lo ^ (lo >> 14)) & 0x0000CCCCU;
  lo = lo ^ t ^ (t << 14);
  for (unsigned i = 0; i < 4U; ++i) {
    const uint8_t hb = (uint8_t)(hi >> (i * 8U));
    const uint8_t lb = (uint8_t)(lo >> (i * 8U));
    out_rev[i] = (uint8_t)(((hb & 0x0FU) << 4) | (lb & 0x0FU));
    out_rev[i + 4U] = (uint8_t)((hb & 0xF0U) | (lb >> 4));
  }
}

/*
 * Single-pass sequential transpose of one vertical band from SRAM portrait buffer into band-local
 * PSRAM TX buffer (stride = s_bands[band].cols <= 32 B). Writes each active gate's contiguous
 * bytes once instead of thrashing 480 PSRAM cache lines across multiple column passes.
 */
static void prv_transpose_band_sparse(const uint8_t *port_band, unsigned band, uint16_t col0,
                                      uint16_t n_cols, uint8_t *plane, unsigned plane_idx) {
  const uint16_t stride = s_bands[band].cols;
  const uint16_t local_c0 = (uint16_t)(col0 - s_bands[band].cb0);
  uint8_t *dst_base = plane + s_bands[band].offset;
  struct dirty_rect *rect = &s_cur_rect[band][plane_idx];
  uint8_t row8[8][BAND_MAX_COLS];

  for (uint16_t bx = 0U; bx < FB_ROW_BYTES; ++bx) {
    const uint16_t cy_base = (uint16_t)((FB_ROW_BYTES - 1U - bx) * 8U);
    uint8_t active_b = 0U;
    uint16_t first = n_cols, last = 0;
    memset(row8, 0, sizeof(row8));
    for (uint16_t c = 0U; c < n_cols; ++c) {
      const uint8_t *p = port_band + (uint32_t)c * 8U * FB_ROW_BYTES + bx;
      const uint8_t in[8] = {p[0 * FB_ROW_BYTES], p[1 * FB_ROW_BYTES], p[2 * FB_ROW_BYTES],
                             p[3 * FB_ROW_BYTES], p[4 * FB_ROW_BYTES], p[5 * FB_ROW_BYTES],
                             p[6 * FB_ROW_BYTES], p[7 * FB_ROW_BYTES]};
      // Each bit position maps to one gate, irrespective of source row.
      uint8_t gates = in[0] | in[1] | in[2] | in[3] | in[4] | in[5] | in[6] | in[7];
      if (!gates) {
        continue;
      }
      if (!active_b) {
        first = c;
      }
      last = c;
      active_b |= gates;
      uint8_t out[8];
      prv_transpose_8x8(in, out);
      for (unsigned b = 0U; b < 8U; ++b) {
        row8[b][c] = out[b];
      }
    }
    if (!active_b) {
      continue;
    }
    const uint16_t cy0 = cy_base + __builtin_ctz(active_b);
    const uint16_t cy1 = cy_base + 31 - __builtin_clz(active_b);
    prv_rect_add(rect, cy0, cy1, col0 + first);
    prv_rect_add(rect, cy0, cy1, col0 + last);
    s_drv_cy0 = PBL_MIN(s_drv_cy0, cy0);
    s_drv_cy1 = PBL_MAX(s_drv_cy1, cy1);
    if (n_cols == BAND_MAX_COLS) {
      memcpy(dst_base + (size_t)cy_base * stride, row8, sizeof(row8));
      continue;
    }
    for (unsigned b = 0U; b < 8U; ++b) {
      if ((active_b & (1U << b)) != 0U) {
        memcpy(dst_base + (size_t)(cy_base + b) * stride + local_c0, row8[b], n_cols);
      }
    }
  }
}

/* Dense blocked transpose into flat 100 B/gate layout for full-screen binary clean refreshes. */
static void prv_transpose_binary(const struct epd_fast_plan *plan, uint8_t *tx_img, uint8_t *tx_inv,
                                 bool fill_inv) {
  uint8_t row8[8][BAND_MAX_COLS];
  uint8_t inv8[8][BAND_MAX_COLS];
  for (uint16_t col0 = 0U; col0 < SCAN_ROW_BYTES; col0 = (uint16_t)(col0 + BAND_MAX_COLS)) {
    const uint16_t n_cols =
        (uint16_t)PBL_MIN((unsigned)BAND_MAX_COLS, (unsigned)(SCAN_ROW_BYTES - col0));
    epd_fast_plan_emit_binary_band(plan, (uint16_t)(col0 * 8U), (uint16_t)(n_cols * 8U),
                                   s_band_blk);
    for (uint16_t bx = 0U; bx < FB_ROW_BYTES; ++bx) {
      for (uint16_t c = 0U; c < n_cols; ++c) {
        const uint8_t *p = s_band_blk + (uint32_t)c * 8U * FB_ROW_BYTES + bx;
        const uint8_t in[8] = {p[0 * FB_ROW_BYTES], p[1 * FB_ROW_BYTES], p[2 * FB_ROW_BYTES],
                               p[3 * FB_ROW_BYTES], p[4 * FB_ROW_BYTES], p[5 * FB_ROW_BYTES],
                               p[6 * FB_ROW_BYTES], p[7 * FB_ROW_BYTES]};
        uint8_t out[8];
        if ((in[0] | in[1] | in[2] | in[3] | in[4] | in[5] | in[6] | in[7]) == 0U) {
          memset(out, 0, sizeof(out));
        } else {
          prv_transpose_8x8(in, out);
        }
        for (unsigned b = 0U; b < 8U; ++b) {
          row8[b][c] = out[b];
          if (fill_inv) {
            inv8[b][c] = (uint8_t)(~out[b]);
          }
        }
      }
      const uint16_t cy_base = (uint16_t)((FB_ROW_BYTES - 1U - bx) * 8U);
      for (unsigned b = 0U; b < 8U; ++b) {
        const size_t off = (size_t)(cy_base + b) * SCAN_ROW_BYTES + col0;
        memcpy(tx_img + off, row8[b], n_cols);
        if (fill_inv) {
          memcpy(tx_inv + off, inv8[b], n_cols);
        }
      }
    }
  }
}

#if defined(CONFIG_READER_GREY) && defined(CONFIG_DISPLAY_UC8279_X4)
// Keep the last target in one controller plane. The other plane is two frames
// old, so its upload must cover both the current and previous dirty rectangles.
static void prv_prepare_scroll(const struct epd_fast_plan *plan) {
  uint8_t *next = s_scroll_reverse ? s_tx_blk : s_tx_wht;
  uint8_t *prev = s_scroll_reverse ? s_tx_wht : s_tx_blk;
  for (unsigned b = 0; b < DIRTY_BANDS; b++) {
    const uint16_t col = s_bands[b].cb0, cols = s_bands[b].cols;
    const uint16_t y = col * 8, rows = cols * 8;
    const size_t bytes = rows * FB_ROW_BYTES;
    uint8_t *dst = next + s_bands[b].offset;
    uint8_t *old = prev + s_bands[b].offset;
    if (!s_scroll_seed && !epd_fast_plan_mono_band_active(plan, y, rows)) {
      // A band that stopped moving still needs to catch up on the older plane.
      if (s_prev_rect[b][0].dirty) {
        memcpy(dst, old, bytes);
      }
      continue;
    }
    // A scroll may return to its starting image. Settle every moved pixel,
    // but only transpose columns that changed in this frame.
    alignas(4) uint8_t columns[FB_ROW_BYTES];
    const bool tracked = epd_fast_plan_track_motion_band(plan, y, rows, s_driven, columns);
    s_untracked_motion |= !tracked;
    if (s_scroll_seed) {
      // Reconstruct the initial source, including grey pixels still being driven.
      epd_fast_plan_emit_band(plan, y, rows, false, s_band_blk, s_band_wht);
      for (size_t i = 0; i < bytes; i++) {
        s_band_blk[i] |= s_band_wht[i];
      }
    }
    memcpy(s_band_wht, plan->mem.target + (size_t)y * FB_ROW_BYTES, bytes);
    struct dirty_rect *rect = &s_cur_rect[b][0];
    for (unsigned bx = 0; bx < FB_ROW_BYTES; bx++) {
      const unsigned gate = (FB_ROW_BYTES - 1 - bx) * 8;
      if (tracked && !s_scroll_seed && !columns[bx]) {
        const struct dirty_rect *prior = &s_prev_rect[b][0];
        if (prior->dirty && gate <= prior->cy1 && gate + 7 >= prior->cy0) {
          memcpy(dst + gate * cols, old + gate * cols, 8 * cols);
        }
        continue;
      }
      uint8_t tile[8 * BAND_MAX_COLS], source[8 * BAND_MAX_COLS];
      for (unsigned c = 0; c < cols; c++) {
        const unsigned off = c * 8 * FB_ROW_BYTES + bx;
        uint8_t in[8], out[8];
        for (unsigned j = 0; j < 8; j++) {
          in[j] = s_band_wht[off + j * FB_ROW_BYTES];
        }
        prv_transpose_8x8(in, out);
        for (unsigned j = 0; j < 8; j++) {
          tile[j * cols + c] = out[j];
        }
        if (s_scroll_seed) {
          for (unsigned j = 0; j < 8; j++) {
            in[j] ^= s_band_blk[off + j * FB_ROW_BYTES];
          }
          prv_transpose_8x8(in, out);
          for (unsigned j = 0; j < 8; j++) {
            source[j * cols + c] = out[j];
          }
        }
      }
      if (s_scroll_seed) {
        memcpy(old + gate * cols, source, 8 * cols);
      }
      if (memcmp(old + gate * cols, tile, 8 * cols)) {
        prv_rect_add(rect, gate, gate + 7, col);
        prv_rect_add(rect, gate, gate + 7, col + cols - 1);
        s_drv_cy0 = PBL_MIN(s_drv_cy0, gate);
        s_drv_cy1 = PBL_MAX(s_drv_cy1, gate + 7);
      }
      memcpy(dst + gate * cols, tile, 8 * cols);
    }
  }
}
#endif

/*
 * Prepare both drive masks into band-local s_tx_blk / s_tx_wht under eng->lock (overlapped with
 * any prior in-flight DRF). Only touches active bands intersecting the planner's dirty row span.
 */
static void prv_prepare_masks(void *ctx, const struct epd_fast_plan *plan, uint16_t y0, uint16_t y1,
                              bool follow, bool ram_reset) {
  (void)ctx;
  (void)ram_reset;

  memset(s_cur_rect, 0, sizeof(s_cur_rect));
  s_drv_cy0 = SCAN_H;
  s_drv_cy1 = 0U;
#if defined(CONFIG_READER_GREY) && defined(CONFIG_DISPLAY_UC8279_X4)
  const struct pbl_display_ssd1677 *epd = ctx;
  const bool was_scrolling = s_drive.scroll_images;
  s_drive = uc8279_fast_drive_for_plan(plan, epd->state->uc8179, s_fast_frames);
  if (s_drive.scroll_images) {
    s_scroll_seed = !was_scrolling;
    if (s_scroll_seed) {
      s_scroll_reverse = false;
      memset(s_prev_rect, 0, sizeof(s_prev_rect));
    }
    s_tx_zeroed = s_ram_zeroed = false;
    prv_prepare_scroll(plan);
    return;
  }
  s_untracked_motion |= !s_drive.track_masks;
#endif
  if (!s_tx_zeroed) {
    memset(s_tx_blk, 0, PLANE_BYTES);
    memset(s_tx_wht, 0, PLANE_BYTES);
    s_tx_zeroed = true;
  } else {
    for (unsigned b = 0U; b < DIRTY_BANDS; ++b) {
      prv_zero_band_rect(s_tx_blk, b, &s_prev_rect[b][0]);
      prv_zero_band_rect(s_tx_wht, b, &s_prev_rect[b][1]);
    }
  }
  uint16_t ey0 = y0;
  uint16_t ey1 = y1;
  if (plan->mode == EPD_FAST_PLAN_MONO_FULL) {
    if (plan->mono_y0 > plan->mono_y1) {
      ey0 = 1U;
      ey1 = 0U;
    } else {
      const uint16_t my0 = (uint16_t)(plan->mono_y0 & ~7U);
      const uint16_t my1 = (uint16_t)PBL_MIN((unsigned)(FB_H - 1U), (unsigned)(plan->mono_y1 | 7U));
      if (my0 > ey0) {
        ey0 = my0;
      }
      if (my1 < ey1) {
        ey1 = my1;
      }
    }
  }

  if (ey0 <= ey1) {
    const uint16_t cb_start = (uint16_t)(ey0 / 8U);
    const uint16_t cb_end = (uint16_t)(ey1 / 8U);
    for (unsigned b = 0U; b < DIRTY_BANDS; ++b) {
      const uint16_t b_end = (uint16_t)(s_bands[b].cb0 + s_bands[b].cols - 1U);
      if (cb_end < s_bands[b].cb0 || cb_start > b_end) {
        continue;
      }
      const uint16_t col0 = PBL_MAX(cb_start, s_bands[b].cb0);
      const uint16_t col1 = PBL_MIN(cb_end, b_end);
      const uint16_t n_cols = (uint16_t)(col1 - col0 + 1U);
      const uint16_t rows = (uint16_t)(n_cols * 8U);
      if (plan->mode == EPD_FAST_PLAN_MONO_FULL) {
        /* Skip untouched bands in internal SRAM without touching PSRAM or memset. */
        if (!epd_fast_plan_mono_band_active(plan, (uint16_t)(col0 * 8U), rows)) {
          continue;
        }
      } else if (plan->mode == EPD_FAST_PLAN_MONO_TILED) {
        const uint32_t ty0 = (uint32_t)col0 * 2U;
        const uint32_t ty1 = (uint32_t)col1 * 2U + 1U;
        const size_t t_off = (ty0 * plan->tile_w) >> 1;
        const size_t t_len = ((ty1 - ty0 + 1U) * plan->tile_w) >> 1;
        if (!prv_buf_nonzero(plan->mem.tile_map + t_off, t_len)) {
          continue;
        }
      }
      const size_t band_sz = (size_t)rows * FB_ROW_BYTES;
      epd_fast_plan_emit_band(plan, (uint16_t)(col0 * 8U), rows, follow, s_band_blk, s_band_wht);
#if defined(CONFIG_READER_GREY) && defined(CONFIG_DISPLAY_UC8279_X4)
      // Remember which pixels actually received a pulse since the last stock refresh.
      if (s_driven && s_drive.track_masks) {
        uint8_t *dirty = s_driven + (size_t)col0 * 8U * FB_ROW_BYTES;
        for (size_t i = 0; i < band_sz; ++i) {
          const uint8_t mask = s_band_blk[i] | s_band_wht[i];
          if (mask) {
            dirty[i] |= mask;
          }
        }
      }
#endif
      if (prv_buf_nonzero(s_band_blk, band_sz)) {
        prv_transpose_band_sparse(s_band_blk, b, col0, n_cols, s_tx_blk, 0U);
      }
      if (prv_buf_nonzero(s_band_wht, band_sz)) {
        prv_transpose_band_sparse(s_band_wht, b, col0, n_cols, s_tx_wht, 1U);
      }
    }
  }
  /* Explicit all-HOLD scans (PAIR HOLD follow-up or trailing hold) must still drive full gates. */
  if (s_drv_cy0 > s_drv_cy1 && (follow || !plan->cfg.no_trailing_hold)) {
    s_drv_cy0 = 0U;
    s_drv_cy1 = SCAN_H - 1U;
  }
}

static int prv_cmd1(const struct pbl_display_ssd1677 *epd, uint8_t cmd, uint8_t v) {
  return ssd1677_low_cmd(epd, cmd, &v, 1U);
}

/*
 * Upload a 2D controller rect via SRAM strip staging (s_band_blk). When src_base is nullptr,
 * uploads all zeros. Because BAND_BYTES (15,360 B) covers any full band, every dirty band uploads
 * in a single SPI window transfer.
 */
static int prv_upload_rect(const struct pbl_display_ssd1677 *epd, bool is_uc, uint8_t cmd,
                           const uint8_t *src_base, uint16_t src_stride, uint16_t src_cb0,
                           const struct dirty_rect *r) {
  const uint16_t w_bytes = (uint16_t)(r->cxb1 - r->cxb0 + 1U);
  const uint16_t max_gates = (uint16_t)(BAND_BYTES / w_bytes);
  const uint16_t local_c0 = (uint16_t)(r->cxb0 - src_cb0);
  for (uint16_t g = r->cy0; g <= r->cy1; g = (uint16_t)(g + max_gates)) {
    const uint16_t g1 = (uint16_t)PBL_MIN((unsigned)r->cy1, (unsigned)(g + max_gates - 1U));
    const uint16_t cnt = (uint16_t)(g1 - g + 1U);
    const size_t bytes = (size_t)cnt * w_bytes;
    if (src_base == nullptr) {
      memset(s_band_blk, 0, bytes);
    } else if (w_bytes == src_stride && local_c0 == 0U) {
      memcpy(s_band_blk, src_base + (size_t)g * src_stride, bytes);
    } else {
      for (uint16_t i = 0U; i < cnt; ++i) {
        memcpy(s_band_blk + (size_t)i * w_bytes, src_base + (size_t)(g + i) * src_stride + local_c0,
               w_bytes);
      }
    }
    const struct pbl_display_ssd1677_window w = {
      .x0 = r->cxb0,
      .x1 = r->cxb1,
      .y0 = g,
      .y1 = g1,
    };
    int ret;
#ifdef CONFIG_DISPLAY_UC8279_X4
    if (is_uc) {
      ret = uc8279_x4_partial_window(epd, &w);
      if (!ret) {
        ret = ssd1677_low_cmd(epd, cmd, s_band_blk, bytes);
      }
      const int out = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
      if (!ret) {
        ret = out;
      }
    } else
#else
    (void)is_uc;
#endif
    {
      ret = ssd1677_low_ram_window(epd, &w);
      if (!ret) {
        ret = ssd1677_low_cmd(epd, cmd, s_band_blk, bytes);
      }
    }
    if (ret != 0) {
      return ret;
    }
  }
  return 0;
}

/* Zero both visible controller RAM planes (0/0 = HOLD) once after a full clean refresh. */
static int prv_zero_visible_ram(const struct pbl_display_ssd1677 *epd, bool is_uc) {
  static const struct dirty_rect all = {
    .dirty = true,
    .cy0 = 0U,
    .cy1 = SCAN_H - 1U,
    .cxb0 = 0U,
    .cxb1 = SCAN_ROW_BYTES - 1U,
  };
  const uint8_t cmd0 = is_uc ? UC_DTM1 : SSD_WRITE_RAM_RED;
  const uint8_t cmd1 = is_uc ? UC_DTM2 : SSD_WRITE_RAM_BW;
  int ret = prv_upload_rect(epd, is_uc, cmd0, nullptr, 0U, 0U, &all);
  if (!ret) {
    ret = prv_upload_rect(epd, is_uc, cmd1, nullptr, 0U, 0U, &all);
  }
  if (!ret) {
    s_ram_zeroed = true;
    memset(s_prev_rect, 0, sizeof(s_prev_rect));
  }
  return ret;
}

static void prv_rect_union(struct dirty_rect *dst, const struct dirty_rect *a) {
  if (!a->dirty) {
    return;
  }
  if (!dst->dirty) {
    *dst = *a;
  } else {
    dst->cy0 = PBL_MIN(dst->cy0, a->cy0);
    dst->cy1 = PBL_MAX(dst->cy1, a->cy1);
    dst->cxb0 = PBL_MIN(dst->cxb0, a->cxb0);
    dst->cxb1 = PBL_MAX(dst->cxb1, a->cxb1);
  }
}

static int prv_upload_bands(const struct pbl_display_ssd1677 *epd, bool is_uc) {
  for (unsigned b = 0U; b < DIRTY_BANDS; ++b) {
    if (is_uc) {
      // The X4 motion waveform holds at 00. Clear each plane's own previous
      // footprint as the falling and clearing fronts separate.
      struct dirty_rect shared = {0};
#if defined(CONFIG_READER_GREY) && defined(CONFIG_DISPLAY_UC8279_X4)
      const bool separate = s_drive.motion && !epd->state->uc8179;
#else
      const bool separate = false;
#endif
      if (!separate) {
        for (unsigned pl = 0; pl < 2; pl++) {
          prv_rect_union(&shared, &s_cur_rect[b][pl]);
          prv_rect_union(&shared, &s_prev_rect[b][pl]);
        }
      }
      for (unsigned pl = 0U; pl < 2U; ++pl) {
        struct dirty_rect u = shared;
        if (separate) {
          prv_rect_union(&u, &s_cur_rect[b][pl]);
          prv_rect_union(&u, &s_prev_rect[b][pl]);
        }
        if (!u.dirty) {
          continue;
        }
        const uint8_t cmd = pl ? UC_DTM2 : UC_DTM1;
        const uint8_t *src =
            s_cur_rect[b][pl].dirty ? ((pl ? s_tx_wht : s_tx_blk) + s_bands[b].offset) : nullptr;
        const int ret = prv_upload_rect(epd, true, cmd, src, s_bands[b].cols, s_bands[b].cb0, &u);
        if (ret != 0) {
          s_ram_zeroed = false;
          s_tx_zeroed = false;
          memset(s_prev_rect, 0, sizeof(s_prev_rect));
          return ret;
        }
        s_prev_rect[b][pl] = s_cur_rect[b][pl];
      }
      continue;
    }
    for (unsigned pl = 0U; pl < 2U; ++pl) {
      const struct dirty_rect *cr = &s_cur_rect[b][pl];
      const struct dirty_rect *pr = &s_prev_rect[b][pl];
      if (!cr->dirty && !pr->dirty) {
        continue;
      }
      struct dirty_rect u = {0};
      prv_rect_union(&u, cr);
      prv_rect_union(&u, pr);
      const uint8_t cmd = pl ? SSD_WRITE_RAM_BW : SSD_WRITE_RAM_RED;
      const uint8_t *src = cr->dirty ? ((pl ? s_tx_wht : s_tx_blk) + s_bands[b].offset) : nullptr;
      const int ret = prv_upload_rect(epd, false, cmd, src, s_bands[b].cols, s_bands[b].cb0, &u);
      if (ret != 0) {
        s_ram_zeroed = false;
        s_tx_zeroed = false;
        memset(s_prev_rect, 0, sizeof(s_prev_rect));
        return ret;
      }
      s_prev_rect[b][pl] = *cr;
    }
  }
  return 0;
}

/* Zero remaining controller RAM drive rects before leaving fast mode so OLD==NEW==0 on wake. */
static void prv_clear_prev_ram(const struct pbl_display_ssd1677 *epd, bool is_uc) {
  for (unsigned b = 0U; b < DIRTY_BANDS; ++b) {
    for (unsigned pl = 0U; pl < 2U; ++pl) {
      const struct dirty_rect *pr = &s_prev_rect[b][pl];
      if (!pr->dirty) {
        continue;
      }
      const uint8_t cmd =
          is_uc ? (pl ? UC_DTM2 : UC_DTM1) : (pl ? SSD_WRITE_RAM_BW : SSD_WRITE_RAM_RED);
      if (prv_upload_rect(epd, is_uc, cmd, nullptr, 0U, 0U, pr) != 0) {
        s_ram_zeroed = false;
        s_tx_zeroed = false;
        memset(s_prev_rect, 0, sizeof(s_prev_rect));
        return;
      }
      if (s_tx_zeroed) {
        prv_zero_band_rect(pl ? s_tx_wht : s_tx_blk, b, pr);
      }
      s_prev_rect[b][pl].dirty = false;
    }
  }
}

/* ============================================================================
 * Solomon SSD1677 epd_fast_ops (Boox Picco, SSD1677 X4 Pro)
 * ============================================================================ */

static int prv_ssd_full_clean_start(void *ctx, const struct epd_fast_plan *plan) {
  const struct pbl_display_ssd1677 *epd = ctx;
  const struct pbl_display_ssd1677_window all = {0U, SCAN_ROW_BYTES - 1U, 0U, SCAN_H - 1U};
  s_tx_zeroed = false;
  s_ram_zeroed = false;
  s_scan_active = false;
  memset(s_prev_rect, 0, sizeof(s_prev_rect));
  prv_transpose_binary(plan, s_tx_wht, s_tx_blk, false);

  int ret = ssd1677_low_ram_window(epd, &all);
  if (!ret) {
    ret = ssd1677_low_cmd(epd, SSD_WRITE_RAM_RED, s_tx_wht, PLANE_BYTES);
  }
  if (!ret) {
    ret = ssd1677_low_ram_window(epd, &all);
  }
  if (!ret) {
    ret = ssd1677_low_cmd(epd, SSD_WRITE_RAM_BW, s_tx_wht, PLANE_BYTES);
  }
  if (!ret) {
    ret = prv_cmd1(epd, SSD_UPDATE_CTRL1, 0x40U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, SSD_BORDER, 0xC0U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, SSD_TEMP_WRITE, 0x5AU);
  }
  if (!ret) {
    ret = prv_cmd1(epd, SSD_UPDATE_CTRL2, 0xD7U);
  }
  if (!ret) {
    ret = ssd1677_low_cmd(epd, SSD_ACTIVATE, nullptr, 0U);
  }
  return ret;
}

static int prv_ssd_full_clean_wait(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  pbl_sleep_ms(10U);
  const int ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 0, 5U, 5000U);
  epd->state->powered = false;
  return ret;
}

static int prv_ssd_enter_fast(void *ctx, uint8_t frame_rate, uint8_t strength) {
  const struct pbl_display_ssd1677 *epd = ctx;
  const uint8_t frames = (strength >= 1U && strength <= 31U) ? strength : 2U;

  if (!s_tx_zeroed) {
    memset(s_tx_blk, 0, PLANE_BYTES);
    memset(s_tx_wht, 0, PLANE_BYTES);
    s_tx_zeroed = true;
  }

  /*
   * Explicit-mask LUT (default 2 frames):
   *   class 0 (RED=0, BW=0) = HOLD (0 V)
   *   class 1 (RED=0, BW=1) = WHITE (VSL, 0x20 in phase B)
   *   class 2 (RED=1, BW=0) = BLACK (VSH1, 0x10 in phase B)
   *   class 3 (RED=1, BW=1) = HOLD (0 V)
   * FR=0x88 runs at ~9.9 ms/frame on GDEQ0426T82 panels.
   */
  uint8_t lut[SSD_LUT_LEN] = {0};
  lut[10] = 0x20U;
  lut[20] = 0x10U;
  lut[51] = frames;
  lut[99] = 0x01U;
  memset(&lut[100], frame_rate, 5U);

  int ret = ssd1677_low_cmd(epd, SSD_WRITE_LUT, lut, sizeof(lut));
  if (!ret) {
    ret = prv_cmd1(epd, SSD_GATE_VOLTAGE, 0x17U);
  }
  if (!ret) {
    ret = ssd1677_low_cmd(epd, SSD_SOURCE_VOLTAGE, epd->source, sizeof(epd->source));
  }
  if (!ret) {
    ret = prv_cmd1(epd, SSD_VCOM, 0x10U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, SSD_BORDER, 0xC0U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, SSD_UPDATE_CTRL1, 0x00U);
  }
  if (!ret && !s_ram_zeroed) {
    ret = prv_zero_visible_ram(epd, false);
  }
  if (!ret && !epd->state->powered) {
    ret = prv_cmd1(epd, SSD_UPDATE_CTRL2, 0xC0U);
    if (!ret) {
      ret = ssd1677_low_cmd(epd, SSD_ACTIVATE, nullptr, 0U);
    }
    if (!ret) {
      pbl_busy_wait_us(200U);
      ret = ssd1677_low_wait_busy(epd);
    }
    epd->state->powered = (ret == 0);
  }
  return ret;
}

static int prv_ssd_upload_masks(void *ctx, const struct epd_fast_plan *plan, uint16_t y0,
                                uint16_t y1, bool follow) {
  const struct pbl_display_ssd1677 *epd = ctx;
  if (plan != nullptr) {
    prv_prepare_masks(ctx, plan, y0, y1, follow, !s_fast.ram_known);
  }
  return prv_upload_bands(epd, false);
}

static int prv_ssd_scan_start(void *ctx, uint16_t y0, uint16_t y1) {
  const struct pbl_display_ssd1677 *epd = ctx;
  (void)y0;
  (void)y1;
  if (s_drv_cy0 > s_drv_cy1) {
    s_scan_active = false;
    return 0;
  }
  int ret = prv_cmd1(epd, SSD_UPDATE_CTRL2, 0x0CU);
  if (!ret) {
    ret = ssd1677_low_cmd(epd, SSD_ACTIVATE, nullptr, 0U);
  }
  if (!ret) {
    (void)PBL_POLL_BUSY_US(pbl_gpio_get(&epd->busy) != 0, 20U, 1000U);
    s_scan_active = true;
  }
  return ret;
}

static bool prv_ssd_scan_busy(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  return s_scan_active && pbl_gpio_get(&epd->busy) != 0;
}

static int prv_ssd_scan_wait(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  if (!s_scan_active) {
    return 0;
  }
  const int ret = ssd1677_low_wait_busy(epd);
  s_scan_active = false;
  return ret;
}

static int prv_ssd_scan_once(void *ctx, uint16_t y0, uint16_t y1) {
  int ret = prv_ssd_scan_start(ctx, y0, y1);
  if (!ret) {
    ret = prv_ssd_scan_wait(ctx);
  }
  return ret;
}

static int prv_ssd_analog_power(void *ctx, bool on) {
  const struct pbl_display_ssd1677 *epd = ctx;
  if (epd->state->powered == on) {
    return 0;
  }
  int ret = prv_cmd1(epd, SSD_UPDATE_CTRL2, on ? 0xC0U : 0x03U);
  if (!ret) {
    ret = ssd1677_low_cmd(epd, SSD_ACTIVATE, nullptr, 0U);
  }
  if (!ret) {
    pbl_busy_wait_us(200U);
    ret = ssd1677_low_wait_busy(epd);
  }
  if (!ret) {
    epd->state->powered = on;
  }
  return ret;
}

static int prv_ssd_leave_fast(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  prv_clear_prev_ram(epd, false);
  int ret = prv_ssd_analog_power(ctx, false);
  (void)prv_cmd1(epd, SSD_BORDER, 0x80U);
  return ret;
}

static void prv_toggle_lock(void *ctx, bool enable) {
  const struct pbl_display_ssd1677 *epd = ctx;
  struct pbl_display_ssd1677_state *state = epd->state;
  if (!enable) {
    (void)pbl_mutex_lock(&state->lock, PBL_FOREVER);
    state->need_half = true;
    return;
  }
  const uint64_t deadline = pbl_uptime_ms() + 6000U;
  for (;;) {
    (void)pbl_delayed_work_cancel(&state->idle);
    (void)pbl_mutex_lock(&state->lock, PBL_FOREVER);
    bool busy = state->refreshing || state->post_pending;
#ifdef CONFIG_DISPLAY_UC8279_X4
    busy = busy || (state->uc8279 && state->next_pending);
#endif
    if (!busy || pbl_uptime_ms() >= deadline) {
      return;
    }
    pbl_mutex_unlock(&state->lock);
    pbl_sleep_ms(1U);
  }
}

static void prv_toggle_unlock(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  pbl_mutex_unlock(&epd->state->lock);
}

static void prv_notify_complete(void *ctx, int status) {
  const struct pbl_display_ssd1677 *epd = ctx;
  pbl_display_complete(&epd->disp, status);
}

static const struct epd_fast_ops s_ssd_ops = {
  .full_clean_start = prv_ssd_full_clean_start,
  .full_clean_wait = prv_ssd_full_clean_wait,
  .enter_fast = prv_ssd_enter_fast,
  .prepare_masks = prv_prepare_masks,
  .upload_masks = prv_ssd_upload_masks,
  .scan_once = prv_ssd_scan_once,
  .scan_start = prv_ssd_scan_start,
  .scan_busy = prv_ssd_scan_busy,
  .scan_wait = prv_ssd_scan_wait,
  .analog_power = prv_ssd_analog_power,
  .leave_fast = prv_ssd_leave_fast,
  .notify_complete = prv_notify_complete,
  .toggle_lock = prv_toggle_lock,
  .toggle_unlock = prv_toggle_unlock,
};

/* ============================================================================
 * UltraChip UC8279 / UC8179 epd_fast_ops (Xteink X4 Pro, native_xteinkx4pro)
 * ============================================================================ */
#ifdef CONFIG_DISPLAY_UC8279_X4

static int prv_uc_write_full_600(const struct pbl_display_ssd1677 *epd, uint8_t cmd,
                                 const uint8_t *visible_480) {
  int ret = ssd1677_low_cmd(epd, cmd, nullptr, 0U);
  if (!ret) {
    const uint32_t rows = SSD1677_ROWS_PER_WRITE;
    memset(epd->row, 0xFF, rows * SCAN_ROW_BYTES);
    for (unsigned g = 0; g < UC_HIDDEN_GATES && !ret; g += rows) {
      const unsigned n = PBL_MIN(rows, UC_HIDDEN_GATES - g);
      ret = pbl_spi_write(&epd->spi, epd->row, n * SCAN_ROW_BYTES);
    }
  }
  if (!ret) {
    ret = pbl_spi_write(&epd->spi, visible_480, PLANE_BYTES);
  }
  return ret;
}

static int prv_uc_full_clean_start(void *ctx, const struct epd_fast_plan *plan) {
  const struct pbl_display_ssd1677 *epd = ctx;
  struct pbl_display_ssd1677_state *state = epd->state;
  const struct pbl_display_ssd1677_window all = {0U, SCAN_ROW_BYTES - 1U, 0U, SCAN_H - 1U};
  s_tx_zeroed = false;
  s_ram_zeroed = false;
  s_scan_active = false;
  s_du_started = false;
  memset(s_prev_rect, 0, sizeof(s_prev_rect));
  prv_transpose_binary(plan, s_tx_wht, s_tx_blk, true);
  epd_fast_plan_export_binary(plan, s_du_prev);
#ifdef CONFIG_READER_GREY
  s_untracked_motion = false;
  if (s_driven) {
    memset(s_driven, 0, PLANE_BYTES);
  }
#endif

  int ret = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
  if (!ret) {
    ret = prv_uc_write_full_600(epd, UC_DTM2, s_tx_wht);
  }
  if (!ret) {
    /* Write inverse of NEW into OLD so the clearing waveform transitions every visible pixel. */
    ret = uc8279_x4_partial_window(epd, &all);
    if (!ret) {
      ret = ssd1677_low_cmd(epd, UC_DTM1, s_tx_blk, PLANE_BYTES);
    }
    const int out = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
    if (!ret) {
      ret = out;
    }
  }
  if (!ret) {
    if (state->uc8179) {
      static const uint8_t cdi[] = {0x29U, 0x07U};
      ret = ssd1677_low_cmd(epd, UC_CDI, cdi, sizeof(cdi));
    } else {
      ret = prv_cmd1(epd, UC_CDI, 0x97U);
    }
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_CCSET, 0x02U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_TSSET, 0x1EU);
  }
  if (!ret && !state->powered) {
    ret = ssd1677_low_cmd(epd, UC_PON, nullptr, 0U);
    if (!ret) {
      ret = uc8279_x4_wait(epd);
    }
    state->powered = (ret == 0);
    if (state->powered) {
      state->power_off_pending = false;
    }
  }
  if (!ret) {
    const uint8_t psr[2] = {0x17U, state->uc8179 ? 0x0AU : 0x4DU};
    ret = ssd1677_low_cmd(epd, UC_PSR, psr, sizeof(psr));
  }
  if (!ret) {
    ret = ssd1677_low_cmd(epd, UC_DRF, nullptr, 0U);
  }
  if (ret != 0 && state->powered) {
    (void)uc8279_x4_power_off(epd);
  }
  return ret;
}

static int prv_uc_full_clean_wait(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  struct pbl_display_ssd1677_state *state = epd->state;
  (void)PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 0, 1U, 100U);
  int ret = uc8279_x4_wait(epd);
  if (!ret && state->uc8179) {
    static const uint8_t idle_cdi[] = {0xA9U, 0x07U};
    ret = ssd1677_low_cmd(epd, UC_CDI, idle_cdi, sizeof(idle_cdi));
  }
  if (!ret) {
    /* Sync OLD to NEW so both planes agree after the full clean. */
    ret = prv_uc_write_full_600(epd, UC_DTM1, s_tx_wht);
  }
  const int pof = uc8279_x4_power_off(epd);
  if (!ret) {
    ret = pof;
  }
  if (!ret) {
    state->completed_drives++;
    state->full_mono_drives++;
    state->last_drive = UC8279_DRIVE_FULL;
  }
  return ret;
}

static int prv_uc_du_start(void *ctx, const struct epd_fast_plan *plan, bool force_clear) {
  const struct pbl_display_ssd1677 *epd = ctx;
  struct pbl_display_ssd1677_state *state = epd->state;
  const bool uc8179 = state->uc8179;
  s_du_started = false;
  s_du_force_clear = force_clear;
#ifdef CONFIG_SHELL
  if (force_clear) {
    state->last_settle_pixels = FB_W * FB_H;
  }
#endif
  const uint8_t *binary = plan->mem.target;
  if (plan->mode == EPD_FAST_PLAN_GRAY_FULL) {
    epd_fast_plan_export_binary(plan, s_du_binary);
    binary = s_du_binary;
  }

#ifdef CONFIG_READER_GREY
  if (s_untracked_motion && s_driven) {
    memset(s_driven, 0, PLANE_BYTES);
  } else if (s_driven && force_clear && plan->mode == EPD_FAST_PLAN_GRAY_FULL) {
    // Force only pulsed pixels to the new binary rail. Elsewhere, preserve the actual
    // previous image so unchanged black and white both use the stock hold waveform.
    static_assert(PLANE_BYTES % sizeof(uint32_t) == 0);
#ifdef CONFIG_SHELL
    unsigned changed = 0;
#endif
    for (size_t i = 0; i < PLANE_BYTES; i += 4) {
      uint32_t old, target, mask;
      memcpy(&old, s_du_prev + i, 4);
      memcpy(&target, s_du_binary + i, 4);
      memcpy(&mask, s_driven + i, 4);
      old = (old & ~mask) | (~target & mask);
      memcpy(s_du_prev + i, &old, 4);
#ifdef CONFIG_SHELL
      changed += __builtin_popcount(old ^ target);
#endif
    }
#ifdef CONFIG_SHELL
    state->last_settle_pixels = changed;
#endif
    memset(s_driven, 0, PLANE_BYTES);
    force_clear = false;
  }
  s_untracked_motion = false;
#endif
  if (force_clear) {
    s_tx_zeroed = false;
    s_ram_zeroed = false;
    s_scan_active = false;
    memset(s_prev_rect, 0, sizeof(s_prev_rect));
    prv_transpose_binary(plan, s_tx_wht, s_tx_blk, true);
    memcpy(s_du_prev, binary, PLANE_BYTES);
    s_du_win = (struct pbl_display_ssd1677_window){0U, SCAN_ROW_BYTES - 1U, 0U, SCAN_H - 1U};
    s_du_bytes = PLANE_BYTES;
  } else {
    uint16_t py0 = FB_H, py1 = 0U;
    uint16_t bx0 = FB_ROW_BYTES, bx1 = 0U;
    for (uint16_t y = 0U; y < FB_H; ++y) {
      const uint8_t *old_r = s_du_prev + (uint32_t)y * FB_ROW_BYTES;
      const uint8_t *new_r = binary + (uint32_t)y * FB_ROW_BYTES;
      if (memcmp(old_r, new_r, FB_ROW_BYTES) == 0) {
        continue;
      }
      if (y < py0) {
        py0 = y;
      }
      py1 = y;
      for (uint16_t bx = 0U; bx < FB_ROW_BYTES; ++bx) {
        if (old_r[bx] != new_r[bx]) {
          if (bx < bx0) {
            bx0 = bx;
          }
          if (bx > bx1) {
            bx1 = bx;
          }
        }
      }
    }
    if (py0 > py1) {
      return 0;
    }

#ifdef CONFIG_READER_GREY
    // Match DTM coverage to the gate-only DRF. Fast scans leave mask data outside dirty rows.
    if (!uc8179) {
      py0 = 0;
      py1 = FB_H - 1;
    }
#endif
    py0 &= (uint16_t)~7U;
    py1 = (uint16_t)PBL_MIN((unsigned)(FB_H - 1U), (unsigned)(py1 | 7U));
    const uint16_t cb0 = (uint16_t)(py0 / 8U);
    const uint16_t cb1 = (uint16_t)(py1 / 8U);
    const uint16_t w_cols = (uint16_t)(cb1 - cb0 + 1U);
    const uint16_t cy0 = (uint16_t)((FB_ROW_BYTES - 1U - bx1) * 8U);
    const uint16_t cy1 = (uint16_t)((FB_ROW_BYTES - 1U - bx0) * 8U + 7U);
    const uint16_t w_gates = (uint16_t)((bx1 - bx0 + 1U) * 8U);

    s_tx_zeroed = false;
    s_ram_zeroed = false;
    s_scan_active = false;
    memset(s_prev_rect, 0, sizeof(s_prev_rect));
    s_du_win = (struct pbl_display_ssd1677_window){cb0, cb1, cy0, cy1};
    s_du_bytes = (size_t)w_gates * w_cols;

    uint16_t cy_local = 0U;
    for (int bx = (int)bx1; bx >= (int)bx0; --bx, cy_local = (uint16_t)(cy_local + 8U)) {
      for (uint16_t c = 0U; c < w_cols; ++c) {
        const uint32_t row_base = (uint32_t)(cb0 + c) * 8U * FB_ROW_BYTES + (uint32_t)bx;
        const uint8_t *po = s_du_prev + row_base;
        const uint8_t *pn = binary + row_base;
        const uint8_t in_o[8] = {po[0 * FB_ROW_BYTES], po[1 * FB_ROW_BYTES], po[2 * FB_ROW_BYTES],
                                 po[3 * FB_ROW_BYTES], po[4 * FB_ROW_BYTES], po[5 * FB_ROW_BYTES],
                                 po[6 * FB_ROW_BYTES], po[7 * FB_ROW_BYTES]};
        const uint8_t in_n[8] = {pn[0 * FB_ROW_BYTES], pn[1 * FB_ROW_BYTES], pn[2 * FB_ROW_BYTES],
                                 pn[3 * FB_ROW_BYTES], pn[4 * FB_ROW_BYTES], pn[5 * FB_ROW_BYTES],
                                 pn[6 * FB_ROW_BYTES], pn[7 * FB_ROW_BYTES]};
        uint8_t out_o[8], out_n[8];
        prv_transpose_8x8(in_o, out_o);
        prv_transpose_8x8(in_n, out_n);
        for (unsigned b = 0U; b < 8U; ++b) {
          s_band_blk[b * SCAN_ROW_BYTES + c] = out_o[b];
          s_band_wht[b * SCAN_ROW_BYTES + c] = out_n[b];
        }
      }
      for (unsigned b = 0U; b < 8U; ++b) {
        const size_t off = (size_t)(cy_local + b) * w_cols;
        memcpy(s_tx_blk + off, s_band_blk + b * SCAN_ROW_BYTES, w_cols);
        memcpy(s_tx_wht + off, s_band_wht + b * SCAN_ROW_BYTES, w_cols);
      }
    }
    memcpy(s_du_prev + (uint32_t)py0 * FB_ROW_BYTES, binary + (uint32_t)py0 * FB_ROW_BYTES,
           (size_t)(py1 - py0 + 1U) * FB_ROW_BYTES);
  }

  int ret = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
  if (!ret) {
    ret = uc8279_x4_partial_window(epd, &s_du_win);
    if (!ret) {
      ret = ssd1677_low_cmd(epd, UC_DTM1, s_tx_blk, s_du_bytes);
    }
    const int out = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
    if (!ret) {
      ret = out;
    }
  }
  if (!ret) {
    ret = uc8279_x4_partial_window(epd, &s_du_win);
    if (!ret) {
      ret = ssd1677_low_cmd(epd, UC_DTM2, s_tx_wht, s_du_bytes);
    }
    const int out = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
    if (!ret) {
      ret = out;
    }
  }
  if (!ret) {
    if (uc8179) {
      static const uint8_t cdi[] = {0x29U, 0x07U};
      ret = ssd1677_low_cmd(epd, UC_CDI, cdi, sizeof(cdi));
    } else {
      ret = prv_cmd1(epd, UC_CDI, 0xD7U);
    }
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_CCSET, 0x02U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_TSSET, 0x5AU);
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_PFS, 0x20U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_GATE_SCAN, 0x02U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_PLL, uc8179 ? 0x06U : 0x0EU);
  }
  if (!ret && !state->powered) {
    ret = ssd1677_low_cmd(epd, UC_PON, nullptr, 0U);
    if (!ret) {
      ret = uc8279_x4_wait(epd);
    }
    state->powered = (ret == 0);
    if (state->powered) {
      state->power_off_pending = false;
    }
  }
  if (!ret) {
    /*
     * Gate-only PTL for DRF (x=0..799, y=s_du_win.y0..y1): avoids UC8279 rev 0x68's x0>=400
     * horizontal inverted-stripe errata while keeping partial DTM1/DTM2 SPI uploads above.
     * Untouched columns hold 0 V because prv_uc_du_wait() keeps OLD==NEW across the full panel.
     */
    const struct pbl_display_ssd1677_window drf_win = {
      .x0 = 0U,
      .x1 = SCAN_ROW_BYTES - 1U,
      .y0 = s_du_win.y0,
      .y1 = s_du_win.y1,
    };
    ret = uc8279_x4_partial_window(epd, &drf_win);
    if (!ret) {
      const uint8_t psr[2] = {0x17U, uc8179 ? 0x0AU : 0x4DU};
      ret = ssd1677_low_cmd(epd, UC_PSR, psr, sizeof(psr));
    }
    if (!ret) {
      ret = ssd1677_low_cmd(epd, UC_DRF, nullptr, 0U);
    }
    if (ret != 0) {
      (void)ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
    }
  }
  if (!ret) {
    s_du_started = true;
  } else if (state->powered) {
    (void)uc8279_x4_power_off(epd);
  }
  return ret;
}

static int prv_uc_du_wait(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  struct pbl_display_ssd1677_state *state = epd->state;
  if (!s_du_started) {
    return 0;
  }
  s_du_started = false;
  (void)PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 0, 1U, 100U);
  int ret = uc8279_x4_wait(epd);
  const int out1 = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
  if (!ret) {
    ret = out1;
  }
  if (!ret) {
    /* Sync OLD to NEW across the dirty window so both controller planes agree at idle. */
    ret = uc8279_x4_partial_window(epd, &s_du_win);
    if (!ret) {
      ret = ssd1677_low_cmd(epd, UC_DTM1, s_tx_wht, s_du_bytes);
    }
    const int out2 = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
    if (!ret) {
      ret = out2;
    }
  }
  if (!ret && state->uc8179) {
    static const uint8_t idle_cdi[] = {0xA9U, 0x07U};
    ret = ssd1677_low_cmd(epd, UC_CDI, idle_cdi, sizeof(idle_cdi));
  }
  if (!ret) {
    state->completed_drives++;
    state->last_drive = s_du_force_clear ? UC8279_DRIVE_TRANSITION : UC8279_DRIVE_PARTIAL;
  }
  return ret;
}

static int prv_uc_load_luts(const struct pbl_display_ssd1677 *epd, uint8_t frames, bool reverse) {
  int ret = 0;
  const bool uc8179 = epd->state->uc8179;
  /*
   * Load all 5 explicit-mask LUT tables with identical total phase duration across 0x20..0x24
   * (VCOM + WW/KW/WK/KK): KW (WHITE) and WK (BLACK) drive `frames` each, VCOM/WW/KK hold for
   * `frames`, giving zero phase mismatch and ~31 ms DRF busy at 127 Hz (PLL 0x1F) with 1F/1F.
   */
  for (unsigned i = 0; i < 5U && !ret; ++i) {
    uint8_t lut[60] = {0};
    // When DTM1 is the target, exchange KW and WK. Both hold phases stay identical.
    uint8_t rail = 0;
    if (i == 2U || i == 3U) {
      rail = ((i == 2U) != reverse) ? 2U : 1U;
    }
    size_t len;
    if (uc8179) {
      lut[0] = (uint8_t)(rail << 6);
      lut[1] = frames;
      lut[5] = 1U;
      len = (i == 1U) ? 42U : 60U;
    } else {
      lut[0] = 1U;
      lut[1] = (uint8_t)((rail << 6) | frames);
      lut[5] = 1U;
      lut[6] = 1U;
      len = 49U;
    }
    ret = ssd1677_low_cmd(epd, (uint8_t)(UC_LUT + i), lut, len);
  }
  return ret;
}

static int prv_uc_enter_fast(void *ctx, uint8_t frame_rate, uint8_t strength) {
  const struct pbl_display_ssd1677 *epd = ctx;
  struct pbl_display_ssd1677_state *state = epd->state;
  const bool uc8179 = state->uc8179;
  const uint8_t frames = (strength >= 1U && strength <= 31U) ? strength : 1U;

  int ret = 0;
  if (uc8179) {
    static const uint8_t cdi[] = {0x21U, 0x07U};
    static const uint8_t pwr[] = {0x17U, 0x07U, 0x3FU, 0x3FU, 0x0DU};
    ret = ssd1677_low_cmd(epd, UC_CDI, cdi, sizeof(cdi));
    if (!ret) {
      ret = prv_cmd1(epd, UC_CCSET, 0x02U);
    }
    if (!ret) {
      ret = prv_cmd1(epd, UC_TSSET, 0x5AU);
    }
    if (!ret) {
      ret = ssd1677_low_cmd(epd, UC_PWR, pwr, sizeof(pwr));
    }
  } else {
    static const uint8_t pwr[] = {0x17U, 0x00U, 0x78U, 0x78U, 0x14U};
    ret = prv_cmd1(epd, UC_CDI, 0xD7U);
    if (!ret) {
      ret = prv_cmd1(epd, UC_CCSET, 0x02U);
    }
    if (!ret) {
      ret = prv_cmd1(epd, UC_TSSET, 0x5AU);
    }
    if (!ret && !state->powered) {
      /* Factory X4 Pro image-waveform source rails (+-15 V) must precede PON. */
      ret = ssd1677_low_cmd(epd, UC_PWR, pwr, sizeof(pwr));
    }
  }

  if (!ret && !state->powered) {
    ret = ssd1677_low_cmd(epd, UC_PON, nullptr, 0U);
    if (!ret) {
      ret = uc8279_x4_wait(epd);
    }
    state->powered = (ret == 0);
    if (state->powered) {
      state->power_off_pending = false;
    }
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_PFS, 0x20U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_GATE_SCAN, 0x02U);
  }
  if (!ret) {
    const uint8_t psr[2] = {uc8179 ? 0x3FU : 0x37U, uc8179 ? 0x0AU : 0x4DU};
    ret = ssd1677_low_cmd(epd, UC_PSR, psr, sizeof(psr));
  }
  if (!ret && !uc8179) {
    /* Skip 2 idle LUT frames (-15.7 ms per DRF at 127 Hz); cleared on leave_fast(). */
    static const uint8_t lopt_fast[3] = {0x80U, 0x00U, 0x00U};
    ret = ssd1677_low_cmd(epd, UC_LUTOPT, lopt_fast, sizeof(lopt_fast));
  }
  if (!ret) {
    /* Factory X4 Pro image-waveform VCOM_DC (0x24) on UC8279, 0x21 on UC8179. */
    ret = prv_cmd1(epd, UC_VDCS, uc8179 ? 0x21U : 0x24U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_PLL, frame_rate);
  }

  if (!ret) {
    ret = prv_uc_load_luts(epd, frames, false);
#ifdef CONFIG_READER_GREY
    s_drive.scroll_images = false;
    s_loaded_frames = frames;
    s_fast_frames = frames;
    s_fast_rate = frame_rate;
#endif
  }
  if (ret != 0) {
    const uint8_t psr_otp[2] = {0x17U, uc8179 ? 0x0AU : 0x4DU};
    (void)ssd1677_low_cmd(epd, UC_PSR, psr_otp, sizeof(psr_otp));
    if (!uc8179) {
      static const uint8_t lopt_norm[3] = {0x00U, 0x00U, 0x00U};
      (void)ssd1677_low_cmd(epd, UC_LUTOPT, lopt_norm, sizeof(lopt_norm));
    }
    (void)prv_cmd1(epd, UC_PLL, uc8179 ? 0x06U : 0x0EU);
    if (state->powered) {
      (void)uc8279_x4_power_off(epd);
    }
  }
  return ret;
}

static int prv_uc_upload_masks(void *ctx, const struct epd_fast_plan *plan, uint16_t y0,
                               uint16_t y1, bool follow) {
  const struct pbl_display_ssd1677 *epd = ctx;
  if (plan != nullptr) {
    prv_prepare_masks(ctx, plan, y0, y1, follow, !s_fast.ram_known);
  }
#ifdef CONFIG_READER_GREY
  const uint8_t frames = s_drive.frames;
  if (!epd->state->uc8179 && (frames != s_loaded_frames || s_drive.scroll_images)) {
    int ret = prv_uc_load_luts(epd, frames, s_drive.scroll_images && s_scroll_reverse);
    if (ret) {
      return ret;
    }
    s_loaded_frames = frames;
  }
  if (s_drive.scroll_images) {
    for (unsigned b = 0; b < DIRTY_BANDS; b++) {
      const uint16_t col = s_bands[b].cb0, cols = s_bands[b].cols;
      struct dirty_rect u = s_cur_rect[b][0];
      prv_rect_union(&u, &s_prev_rect[b][0]);
      if (s_scroll_seed) {
        u = (struct dirty_rect){
          .dirty = true,
          .cy0 = 0,
          .cy1 = SCAN_H - 1,
          .cxb0 = col,
          .cxb1 = col + cols - 1
        };
        int ret = prv_upload_rect(epd, true, UC_DTM1, s_tx_blk + s_bands[b].offset, cols, col, &u);
        if (ret) {
          return ret;
        }
      }
      if (u.dirty) {
        uint8_t *next = s_scroll_reverse ? s_tx_blk : s_tx_wht;
        int ret = prv_upload_rect(epd, true, s_scroll_reverse ? UC_DTM1 : UC_DTM2,
                                  next + s_bands[b].offset, cols, col, &u);
        if (ret) {
          return ret;
        }
      }
      s_prev_rect[b][0] = s_cur_rect[b][0];
    }
    s_scroll_reverse = !s_scroll_reverse;
    return 0;
  }
#endif
  // A scroll seeds both planes directly. Only explicit masks require a zero baseline.
  if (!s_ram_zeroed) {
    int ret = prv_zero_visible_ram(epd, true);
    if (ret) {
      return ret;
    }
  }
  return prv_upload_bands(epd, true);
}

static int prv_uc_scan_start(void *ctx, uint16_t y0, uint16_t y1) {
  const struct pbl_display_ssd1677 *epd = ctx;
  (void)y0;
  (void)y1;
  if (s_drv_cy0 > s_drv_cy1) {
    s_scan_active = false;
    return 0;
  }
  /*
   * Gate-only PTL (x=0..799, cy=s_drv_cy0..s_drv_cy1) with PT_SCAN=0 (scan strictly inside the
   * partial gate window): avoids both UC8279 rev 0x68's x0>=400 horizontal white-line glitch and
   * the 6 undriven vertical gate columns produced in custom-LUT mode when PT_SCAN=1 scans the
   * 120 hidden off-glass gates.
   */
  const uint16_t gy0 = (uint16_t)(s_drv_cy0 + UC_HIDDEN_GATES);
  const uint16_t gy1 = (uint16_t)(s_drv_cy1 + UC_HIDDEN_GATES);
  const uint8_t coords[9] = {
    0U,
    0U,
    (uint8_t)((SCAN_W - 1U) >> 8),
    (uint8_t)(SCAN_W - 1U),
    (uint8_t)(gy0 >> 8),
    (uint8_t)gy0,
    (uint8_t)(gy1 >> 8),
    (uint8_t)gy1,
    0U,
  };
  int ret = ssd1677_low_cmd(epd, UC_PTIN, nullptr, 0U);
  if (!ret) {
    ret = ssd1677_low_cmd(epd, UC_PTL, coords, sizeof(coords));
#ifdef CONFIG_READER_GREY
    // Reassert register LUT mode inside PTL as in the X4 Pro video driver.
    if (!ret && !epd->state->uc8179) {
      const uint8_t psr[] = {0x37U, 0x4DU};
      ret = ssd1677_low_cmd(epd, UC_PSR, psr, sizeof(psr));
      if (!ret) {
        ret = prv_cmd1(epd, UC_PLL, s_fast_rate);
      }
    }
#endif
    if (!ret) {
      ret = ssd1677_low_cmd(epd, UC_DRF, nullptr, 0U);
    }
    if (ret != 0) {
      (void)ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
    }
  }
  if (!ret) {
    (void)PBL_POLL_BUSY_US(pbl_gpio_get(&epd->busy) == 0, 20U, 4000U);
#if defined(CONFIG_SHELL) && defined(CONFIG_READER_GREY)
    // The next frame can replace the dirty bounds before scan_wait.
    epd->state->scroll_gates = s_drive.scroll_images ? s_drv_cy1 - s_drv_cy0 + 1 : 0;
    epd->state->scroll_start_ms = (uint32_t)pbl_uptime_ms();
#endif
    s_scan_active = true;
  }
  return ret;
}

static bool prv_uc_scan_busy(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  return s_scan_active && pbl_gpio_get(&epd->busy) == 0;
}

static int prv_uc_scan_wait(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  if (!s_scan_active) {
    return 0;
  }
  int ret = uc8279_x4_wait_ready(epd);
  const int out = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
  s_scan_active = false;
  if (!ret) {
    ret = out;
  }
  if (!ret) {
    epd->state->completed_drives++;
    epd->state->last_drive = UC8279_DRIVE_PIXEL;
#if defined(CONFIG_SHELL) && defined(CONFIG_READER_GREY)
    if (epd->state->scroll_gates) {
      const unsigned bucket = (epd->state->scroll_gates - 1U) / 120U;
      epd->state->scroll_samples[bucket]++;
      epd->state->scroll_elapsed_ms[bucket] +=
          (uint32_t)pbl_uptime_ms() - epd->state->scroll_start_ms;
    }
#endif
  }
  return ret;
}

static int prv_uc_scan_once(void *ctx, uint16_t y0, uint16_t y1) {
  int ret = prv_uc_scan_start(ctx, y0, y1);
  if (!ret) {
    ret = prv_uc_scan_wait(ctx);
  }
  return ret;
}

static int prv_uc_leave_fast(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  const bool uc8179 = epd->state->uc8179;
  (void)ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
#ifdef CONFIG_READER_GREY
  // Absolute images get replaced on the next upload. They are never reused as masks.
  if (s_drive.scroll_images) {
    s_drive.scroll_images = false;
    memset(s_prev_rect, 0, sizeof(s_prev_rect));
  } else
#endif
  {
    prv_clear_prev_ram(epd, true);
  }
  if (!uc8179) {
    static const uint8_t lopt_norm[3] = {0x00U, 0x00U, 0x00U};
    (void)ssd1677_low_cmd(epd, UC_LUTOPT, lopt_norm, sizeof(lopt_norm));
  }
  (void)prv_cmd1(epd, UC_PLL, uc8179 ? 0x06U : 0x0EU);
  if (uc8179) {
    static const uint8_t idle_cdi[] = {0xA9U, 0x07U};
    (void)ssd1677_low_cmd(epd, UC_CDI, idle_cdi, sizeof(idle_cdi));
  }
  return uc8279_x4_power_off(epd);
}

static const struct epd_fast_ops s_uc_ops = {
  .full_clean_start = prv_uc_full_clean_start,
  .full_clean_wait = prv_uc_full_clean_wait,
  .du_refresh_start = prv_uc_du_start,
  .du_refresh_wait = prv_uc_du_wait,
  .enter_fast = prv_uc_enter_fast,
  .prepare_masks = prv_prepare_masks,
  .upload_masks = prv_uc_upload_masks,
  .scan_once = prv_uc_scan_once,
  .scan_start = prv_uc_scan_start,
  .scan_busy = prv_uc_scan_busy,
  .scan_wait_event = uc8279_x4_wait_event,
  .scan_wait = prv_uc_scan_wait,
  .analog_power = nullptr,
  .leave_fast = prv_uc_leave_fast,
  .notify_complete = prv_notify_complete,
  .toggle_lock = prv_toggle_lock,
  .toggle_unlock = prv_toggle_unlock,
};
#endif /* CONFIG_DISPLAY_UC8279_X4 */

int ssd1677_fast_init(const struct pbl_display_ssd1677 *epd) {
  if (epd->disp.props.width != FB_W || epd->disp.props.height != FB_H || !epd->quarter ||
      epd->scale != 1U) {
    return -ENOTSUP;
  }
  if (s_fast.ready) {
    return 0;
  }

  const size_t mono_size = EPD_FAST_MONO_BYTES(FB_W, FB_H);
  epd_fast_pixel_t *pixels = nullptr;
  uint8_t *active = nullptr;
#ifdef CONFIG_READER_GREY
  // Reserve the whole optical model together, leaving a monochrome fallback.
  const size_t pixel_bytes = sizeof(*pixels) * FB_W * FB_H;
  if (pbl_psram_free() >= pixel_bytes + 8 * mono_size) {
    pixels = pbl_psram_alloc(pixel_bytes);
    active = pbl_psram_alloc(mono_size);
#ifdef CONFIG_DISPLAY_UC8279_X4
    s_du_binary = pbl_psram_alloc(mono_size);
    if (epd->state->uc8279 && !epd->state->uc8179 && pbl_psram_free() >= 6 * mono_size) {
      s_driven = pbl_psram_alloc(mono_size);
    }
#endif
  }
#endif
  const bool grey = pixels && active
#ifdef CONFIG_DISPLAY_UC8279_X4
                    && s_du_binary
#endif
      ;
  uint8_t *target = pbl_psram_alloc(grey ? 2 * mono_size : mono_size);
  // Only one planner runs at a time. DU reseeds the full optical model after motion.
  uint8_t *mono_counts = grey ? (uint8_t *)pixels : pbl_psram_alloc(4 * mono_size);
  s_tx_blk = pbl_psram_alloc(PLANE_BYTES);
  s_tx_wht = pbl_psram_alloc(PLANE_BYTES);
#ifdef CONFIG_DISPLAY_UC8279_X4
  s_du_prev = epd->state->uc8279 ? pbl_psram_alloc(PLANE_BYTES) : nullptr;
  if (epd->state->uc8279 && !s_du_prev) {
    PBL_LOG_WRN("ssd1677_fast: PSRAM unavailable, using stock refresh");
    return -ENOMEM;
  }
#endif
  if (!target || (!grey && !mono_counts) || !s_tx_blk || !s_tx_wht) {
    PBL_LOG_WRN("ssd1677_fast: PSRAM unavailable, using stock refresh");
    return -ENOMEM;
  }

  bool is_uc = false;
  bool is_uc8179 = false;
  const char *name = "ssd1677";
#ifdef CONFIG_DISPLAY_UC8279_X4
  is_uc = epd->state->uc8279;
  if (is_uc) {
    is_uc8179 = epd->state->uc8179;
    name = is_uc8179 ? "uc8179" : "uc8279";
  }
#endif
  /*
   * Exact per-pixel bit-sliced MONO_FULL planner with 100-byte row bitmask, 7-band sequential
   * transpose, and async DRF pipelining. UC8279 uses factory OTP rails/VCOM_DC, 127 Hz PLL 0x1F,
   * LUTOPT 0x80 (skip 2 idle frames). Reader motion groups the drive into one scan.
   */
  const struct epd_fast_gray_config uc8279_cfg = {
#if defined(CONFIG_READER_GREY) && !defined(CONFIG_DISPLAY_UC8279_SIM)
    // The stock binary pass seeds both rails. One short step toward the middle
    // preserves contrast in small secondary labels while softening glyph edges.
    .dose = {{0, 1, 4, 12}, {5, 0, 2, 10}, {6, 2, 0, 8}, {12, 4, 1, 0}},
#else
    .dose = {{0, 2, 4, 12}, {5, 0, 2, 10}, {6, 2, 0, 8}, {12, 4, 2, 0}},
#endif
    .hold_mask = EPD_FAST_HOLD_DEFAULT,
    .retarget_percent = 100U,
    .history_mode = 0U,
    .pair_hold = false,
    .no_trailing_hold = true,
    .mono_black_pulses = grey ? 1U : 7U,
    .mono_white_pulses = grey ? 1U : 7U,
    .video_pulses = grey && !is_uc8179 ? 10U : 7U,
  };
  static const struct epd_fast_gray_config ssd_cfg = {
    .dose = {{0, 1, 2, 6}, {3, 0, 1, 5}, {3, 1, 0, 4}, {6, 2, 1, 0}},
    .hold_mask = EPD_FAST_HOLD_DEFAULT,
    .retarget_percent = 100U,
    .history_mode = 0U,
    .pair_hold = false,
    .no_trailing_hold = true,
    .mono_black_pulses = 6U,
    .mono_white_pulses = 6U,
  };
  const struct epd_fast_config cfg = {
    .name = name,
    .mode = grey ? EPD_FAST_PLAN_GRAY_FULL : EPD_FAST_PLAN_MONO_FULL,
    .format = PBL_DISPLAY_FORMAT_MONO,
    .width = FB_W,
    .height = FB_H,
    .align_rows = 8U,
    .frame_rate = is_uc ? (is_uc8179 ? 0x0FU : 0x1FU) : 0x88U,
    .strength = is_uc ? (is_uc8179 ? 4U : 1U) : 2U,
    .min_pair_period_ms = 20U,
    .idle_off_ms = grey ? 450U : 750U,
    .full_hold_upload = false,
    .ram_volatile = false,
#if defined(CONFIG_DISPLAY_UC8279_SIM) && !defined(CONFIG_READER_GREY)
    .clean_after_scans = 1U,
    .idle_clean_scans = 0U,
    .clean_interval_s = 0U,
#else
    .clean_after_scans = (is_uc && grey) ? 240U : 0U,
    .idle_clean_scans = (is_uc && grey) ? 240U : 60U,
    .idle_clean_ms = 3000U,
    .clean_interval_s = (is_uc && grey) ? 0U : 60U,
#endif
    .gray_cfg = (is_uc && !is_uc8179) ? &uc8279_cfg : &ssd_cfg,
    .buffers =
        {
          .target = target,
          .mono_counts = mono_counts,
          .pixels = pixels,
          .active = active,
        },
#ifdef CONFIG_DISPLAY_UC8279_X4
    .ops = is_uc ? &s_uc_ops : &s_ssd_ops,
#else
    .ops = &s_ssd_ops,
#endif
    .ops_ctx = (void *)epd,
    .thread_stack = s_fast_stack,
    .thread_stack_size = sizeof(s_fast_stack),
  };
  return epd_fast_init(&s_fast, &cfg);
}

bool ssd1677_fast_enabled(void) {
  return epd_fast_enabled(&s_fast);
}

int ssd1677_fast_submit(const struct pbl_display_ssd1677 *epd, const struct pbl_display_buffer *buf,
                        uint16_t y0, uint16_t y1) {
  /*
   * Quarter-turned 270 deg mounting has flip=true (normal upright); flip=false is rotated 180 deg.
   */
  return (int)epd_fast_submit(&s_fast, buf, y0, y1, !epd->state->flip);
}

void ssd1677_fast_invalidate(void) {
  epd_fast_invalidate(&s_fast);
}

void ssd1677_fast_drain(uint32_t timeout_ms) {
  epd_fast_drain(&s_fast, timeout_ms);
}

void ssd1677_fast_request_clean(void) {
  epd_fast_request_clean(&s_fast);
}

#else /* !SSD1677_FAST_HAVE_PSRAM */

int ssd1677_fast_init(const struct pbl_display_ssd1677 *epd) {
  (void)epd;
  return -ENOTSUP;
}

bool ssd1677_fast_enabled(void) {
  return false;
}

int ssd1677_fast_submit(const struct pbl_display_ssd1677 *epd, const struct pbl_display_buffer *buf,
                        uint16_t y0, uint16_t y1) {
  (void)epd;
  (void)buf;
  (void)y0;
  (void)y1;
  return 0;
}

void ssd1677_fast_invalidate(void) {
}

void ssd1677_fast_drain(uint32_t timeout_ms) {
  (void)timeout_ms;
}

void ssd1677_fast_request_clean(void) {
}

#endif /* SSD1677_FAST_HAVE_PSRAM */
