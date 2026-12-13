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
  UC_PLL = 0x30U,
  UC_CDI = 0x50U,
  UC_VDCS = 0x82U,
  UC_PTOUT = 0x92U,
  UC_CCSET = 0xE0U,
  UC_GATE_SCAN = 0xE1U,
  UC_TSSET = 0xE5U,
  UC_HIDDEN_GATES = 120U,
};

static struct epd_fast s_fast;
static uint8_t *s_tx_blk;
static uint8_t *s_tx_wht;
PBL_THREAD_STACK_DEFINE(s_fast_stack, 4096);

/*
 * SWAR 8x8 bit transpose mapping 8 portrait rows (MSB-left, px = bx*8 + (7-b))
 * into 8 landscape gates (cy = (59-bx)*8 + b, cx = y_base + r at bit 7-r).
 */
static inline void prv_transpose_8x8(const uint8_t in[8], uint8_t out_rev[8]) {
  uint64_t x = ((uint64_t)in[0] << 56) | ((uint64_t)in[1] << 48) | ((uint64_t)in[2] << 40) |
               ((uint64_t)in[3] << 32) | ((uint64_t)in[4] << 24) | ((uint64_t)in[5] << 16) |
               ((uint64_t)in[6] << 8) | ((uint64_t)in[7]);
  uint64_t t;
  t = (x ^ (x >> 7)) & 0x00AA00AA00AA00AAULL;
  x = x ^ t ^ (t << 7);
  t = (x ^ (x >> 14)) & 0x0000CCCC0000CCCCULL;
  x = x ^ t ^ (t << 14);
  t = (x ^ (x >> 28)) & 0x00000000F0F0F0F0ULL;
  x = x ^ t ^ (t << 28);
  for (unsigned b = 0; b < 8U; ++b) {
    out_rev[b] = (uint8_t)(x >> (b * 8U));
  }
}

static void prv_transpose_masks(const struct epd_fast_plan *plan, uint16_t y0, uint16_t y1,
                                bool follow, uint8_t *tx_blk, uint8_t *tx_wht) {
  const uint16_t w_bytes = (uint16_t)((y1 - y0 + 1U) / 8U);
  uint8_t blk8[8U * FB_ROW_BYTES];
  uint8_t wht8[8U * FB_ROW_BYTES];

  for (uint16_t y = y0; y <= y1; y = (uint16_t)(y + 8U)) {
    const uint16_t cx_col = (uint16_t)((y - y0) / 8U);
    epd_fast_plan_emit_band(plan, y, 8U, follow, blk8, wht8);
    for (uint16_t bx = 0; bx < FB_ROW_BYTES; ++bx) {
      const uint16_t cy_base = (uint16_t)((FB_ROW_BYTES - 1U - bx) * 8U);
      uint8_t in_b[8], in_w[8], out_b[8], out_w[8];
      for (unsigned r = 0; r < 8U; ++r) {
        in_b[r] = blk8[r * FB_ROW_BYTES + bx];
        in_w[r] = wht8[r * FB_ROW_BYTES + bx];
      }
      prv_transpose_8x8(in_b, out_b);
      prv_transpose_8x8(in_w, out_w);
      for (unsigned b = 0; b < 8U; ++b) {
        const uint32_t off = (uint32_t)(cy_base + b) * w_bytes + cx_col;
        tx_blk[off] = out_b[b];
        tx_wht[off] = out_w[b];
      }
    }
  }
}

static void prv_transpose_binary(const struct epd_fast_plan *plan, uint8_t *tx_img,
                                 uint8_t *tx_inv) {
  uint8_t bin8[8U * FB_ROW_BYTES];
  for (uint16_t y = 0; y < FB_H; y = (uint16_t)(y + 8U)) {
    const uint16_t cx_col = (uint16_t)(y / 8U);
    epd_fast_plan_emit_binary_band(plan, y, 8U, bin8);
    for (uint16_t bx = 0; bx < FB_ROW_BYTES; ++bx) {
      const uint16_t cy_base = (uint16_t)((FB_ROW_BYTES - 1U - bx) * 8U);
      uint8_t in[8], out[8];
      for (unsigned r = 0; r < 8U; ++r) {
        in[r] = bin8[r * FB_ROW_BYTES + bx];
      }
      prv_transpose_8x8(in, out);
      for (unsigned b = 0; b < 8U; ++b) {
        const uint32_t off = (uint32_t)(cy_base + b) * SCAN_ROW_BYTES + cx_col;
        tx_img[off] = out[b];
        if (tx_inv != nullptr) {
          tx_inv[off] = (uint8_t)(~out[b]);
        }
      }
    }
  }
}

static int prv_cmd1(const struct pbl_display_ssd1677 *epd, uint8_t cmd, uint8_t v) {
  return ssd1677_low_cmd(epd, cmd, &v, 1U);
}

/* ============================================================================
 * Solomon SSD1677 epd_fast_ops (Boox Picco, SSD1677 X4 Pro)
 * ============================================================================ */

static int prv_ssd_full_clean_start(void *ctx, const struct epd_fast_plan *plan) {
  const struct pbl_display_ssd1677 *epd = ctx;
  const struct pbl_display_ssd1677_window all = {0U, SCAN_ROW_BYTES - 1U, 0U, SCAN_H - 1U};
  prv_transpose_binary(plan, s_tx_wht, nullptr);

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
  (void)strength;

  /*
   * 1-frame explicit-mask LUT:
   *   class 0 (RED=0, BW=0) = HOLD (0 V)
   *   class 1 (RED=0, BW=1) = WHITE (VSL, 0x20 in phase B)
   *   class 2 (RED=1, BW=0) = BLACK (VSH1, 0x10 in phase B)
   *   class 3 (RED=1, BW=1) = HOLD (0 V)
   * FR=0x88 runs at ~9.9 ms/frame on GDEQ0426T82 panels.
   */
  uint8_t lut[SSD_LUT_LEN] = {0};
  lut[10] = 0x20U;
  lut[20] = 0x10U;
  lut[51] = 1U;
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
  const struct pbl_display_ssd1677_window w = {
    .x0 = (uint16_t)(y0 / 8U),
    .x1 = (uint16_t)(y1 / 8U),
    .y0 = 0U,
    .y1 = SCAN_H - 1U,
  };
  const size_t bytes = (size_t)(w.x1 - w.x0 + 1U) * SCAN_H;
  prv_transpose_masks(plan, y0, y1, follow, s_tx_blk, s_tx_wht);

  int ret = ssd1677_low_ram_window(epd, &w);
  if (!ret) {
    ret = ssd1677_low_cmd(epd, SSD_WRITE_RAM_RED, s_tx_blk, bytes);
  }
  if (!ret) {
    ret = ssd1677_low_ram_window(epd, &w);
  }
  if (!ret) {
    ret = ssd1677_low_cmd(epd, SSD_WRITE_RAM_BW, s_tx_wht, bytes);
  }
  return ret;
}

static int prv_ssd_scan_once(void *ctx, uint16_t y0, uint16_t y1) {
  const struct pbl_display_ssd1677 *epd = ctx;
  (void)y0;
  (void)y1;
  int ret = prv_cmd1(epd, SSD_UPDATE_CTRL2, 0x0CU);
  if (!ret) {
    ret = ssd1677_low_cmd(epd, SSD_ACTIVATE, nullptr, 0U);
  }
  if (!ret) {
    pbl_busy_wait_us(200U);
    ret = ssd1677_low_wait_busy(epd);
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

static const struct epd_fast_ops s_ssd_ops = {
  .full_clean_start = prv_ssd_full_clean_start,
  .full_clean_wait = prv_ssd_full_clean_wait,
  .enter_fast = prv_ssd_enter_fast,
  .upload_masks = prv_ssd_upload_masks,
  .scan_once = prv_ssd_scan_once,
  .analog_power = prv_ssd_analog_power,
  .leave_fast = prv_ssd_leave_fast,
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
  prv_transpose_binary(plan, s_tx_wht, s_tx_blk);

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

static int prv_uc_enter_fast(void *ctx, uint8_t frame_rate, uint8_t strength) {
  const struct pbl_display_ssd1677 *epd = ctx;
  struct pbl_display_ssd1677_state *state = epd->state;
  const bool uc8179 = state->uc8179;
  (void)strength;

  int ret;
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
    if (!ret) {
      ret = ssd1677_low_cmd(epd, UC_PWR, pwr, sizeof(pwr));
    }
  }

  /* PON reloads panel defaults (clears PSR REG bit), so send PON before PSR + LUTs. */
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
  if (!ret) {
    ret = prv_cmd1(epd, UC_VDCS, uc8179 ? 0x21U : 0x24U);
  }
  if (!ret) {
    ret = prv_cmd1(epd, UC_PLL, frame_rate);
  }

  /*
   * Load all 5 2-frame (~10 ms at PLL 0x0F) LUT tables ONCE:
   * 0x22 (KW=0/1) drives WHITE, 0x23 (WK=1/0) drives BLACK, 0x21/0x24 HOLD (0 V).
   */
  for (unsigned i = 0; i < 5U && !ret; ++i) {
    uint8_t lut[60] = {0};
    const uint8_t rail = (i == 2U) ? 2U : ((i == 3U) ? 1U : 0U);
    size_t len;
    if (uc8179) {
      lut[0] = (uint8_t)(rail << 6);
      lut[1] = 2U;
      lut[5] = 1U;
      len = (i == 1U) ? 42U : 60U;
    } else {
      lut[0] = 1U;
      lut[1] = rail ? (uint8_t)((rail << 6) | 2U) : 2U;
      lut[5] = 1U;
      lut[6] = 1U;
      len = 49U;
    }
    ret = ssd1677_low_cmd(epd, (uint8_t)(UC_LUT + i), lut, len);
  }
  if (ret != 0 && state->powered) {
    (void)uc8279_x4_power_off(epd);
  }
  return ret;
}

static int prv_uc_upload_masks(void *ctx, const struct epd_fast_plan *plan, uint16_t y0,
                               uint16_t y1, bool follow) {
  const struct pbl_display_ssd1677 *epd = ctx;
  const struct pbl_display_ssd1677_window w = {
    .x0 = (uint16_t)(y0 / 8U),
    .x1 = (uint16_t)(y1 / 8U),
    .y0 = 0U,
    .y1 = SCAN_H - 1U,
  };
  const size_t bytes = (size_t)(w.x1 - w.x0 + 1U) * SCAN_H;
  prv_transpose_masks(plan, y0, y1, follow, s_tx_blk, s_tx_wht);

  int ret = uc8279_x4_partial_window(epd, &w);
  if (!ret) {
    ret = ssd1677_low_cmd(epd, UC_DTM1, s_tx_blk, bytes);
  }
  if (!ret) {
    ret = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
  }
  if (!ret) {
    ret = uc8279_x4_partial_window(epd, &w);
  }
  if (!ret) {
    ret = ssd1677_low_cmd(epd, UC_DTM2, s_tx_wht, bytes);
  }
  if (!ret) {
    ret = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
  }
  return ret;
}

static int prv_uc_scan_once(void *ctx, uint16_t y0, uint16_t y1) {
  const struct pbl_display_ssd1677 *epd = ctx;
  const struct pbl_display_ssd1677_window w = {
    .x0 = (uint16_t)(y0 / 8U),
    .x1 = (uint16_t)(y1 / 8U),
    .y0 = 0U,
    .y1 = SCAN_H - 1U,
  };
  int ret = uc8279_x4_partial_window(epd, &w);
  if (!ret) {
    ret = ssd1677_low_cmd(epd, UC_DRF, nullptr, 0U);
  }
  if (!ret) {
    /* Short 2-frame scans may complete before the thread resumes; wait for idle regardless. */
    (void)PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 0, 1U, 20U);
    ret = uc8279_x4_wait(epd);
  }
  const int out = ssd1677_low_cmd(epd, UC_PTOUT, nullptr, 0U);
  if (!ret) {
    ret = out;
  }
  if (!ret) {
    epd->state->completed_drives++;
    epd->state->last_drive = UC8279_DRIVE_PIXEL;
  }
  return ret;
}

static int prv_uc_leave_fast(void *ctx) {
  const struct pbl_display_ssd1677 *epd = ctx;
  const bool uc8179 = epd->state->uc8179;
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
  .enter_fast = prv_uc_enter_fast,
  .upload_masks = prv_uc_upload_masks,
  .scan_once = prv_uc_scan_once,
  .analog_power = nullptr,
  .leave_fast = prv_uc_leave_fast,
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

  uint8_t *target = pbl_psram_alloc(EPD_FAST_GRAY2BPP_BYTES(FB_W, FB_H));
  epd_fast_pixel_t *pixels = pbl_psram_alloc((size_t)FB_W * FB_H * sizeof(epd_fast_pixel_t));
  uint8_t *active = pbl_psram_alloc(EPD_FAST_MONO_BYTES(FB_W, FB_H));
  s_tx_blk = pbl_psram_alloc(PLANE_BYTES);
  s_tx_wht = pbl_psram_alloc(PLANE_BYTES);
  if (!target || !pixels || !active || !s_tx_blk || !s_tx_wht) {
    PBL_LOG_WRN("ssd1677_fast: PSRAM unavailable, using stock refresh");
    return -ENOMEM;
  }

  epd_fast_history_t *history = nullptr;
  const size_t hist_bytes = (size_t)FB_W * FB_H * sizeof(epd_fast_history_t);
  if (pbl_psram_free() >= hist_bytes) {
    history = pbl_psram_alloc(hist_bytes);
  }

  bool is_uc = false;
  const char *name = "ssd1677";
#ifdef CONFIG_DISPLAY_UC8279_X4
  is_uc = epd->state->uc8279;
  if (is_uc) {
    name = epd->state->uc8179 ? "uc8179" : "uc8279";
  }
#endif
  const struct epd_fast_config cfg = {
    .name = name,
    .mode = EPD_FAST_PLAN_GRAY_FULL,
    .format = PBL_DISPLAY_FORMAT_MONO,
    .width = FB_W,
    .height = FB_H,
    .align_rows = 8U,
    .frame_rate = is_uc ? 0x0FU : 0x88U,
    .strength = 0U,
    .min_pair_period_ms = 30U,
    .idle_off_ms = 750U,
    .full_hold_upload = false,
    .ram_volatile = false,
#ifdef CONFIG_DISPLAY_UC8279_SIM
    .clean_after_scans = 1U,
    .idle_clean_scans = 0U,
#else
    .clean_after_scans = 0U,
    .idle_clean_scans = 30U,
    .idle_clean_ms = 2500U,
#endif
    .clean_interval_s = 0U,
    .buffers =
        {
          .target = target,
          .pixels = pixels,
          .active = active,
          .history = history,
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

bool ssd1677_fast_submit(const struct pbl_display_ssd1677 *epd,
                         const struct pbl_display_buffer *buf, uint16_t y0, uint16_t y1) {
  /*
   * Quarter-turned 270 deg mounting has flip=true (normal upright); flip=false is rotated 180 deg.
   */
  return epd_fast_submit(&s_fast, buf, y0, y1, !epd->state->flip);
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

bool ssd1677_fast_submit(const struct pbl_display_ssd1677 *epd,
                         const struct pbl_display_buffer *buf, uint16_t y0, uint16_t y1) {
  (void)epd;
  (void)buf;
  (void)y0;
  (void)y1;
  return false;
}

void ssd1677_fast_invalidate(void) {
}

void ssd1677_fast_drain(uint32_t timeout_ms) {
  (void)timeout_ms;
}

void ssd1677_fast_request_clean(void) {
}

#endif /* SSD1677_FAST_HAVE_PSRAM */
