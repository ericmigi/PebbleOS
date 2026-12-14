/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "epd_fast.h"

#include <errno.h>
#include <string.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/display.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/spi.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/thread.h>
#include <pbl/logging/logging.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

PBL_LOG_MODULE_DEFINE(uc8253, LOG_LEVEL_DEBUG);

enum {
  WIDTH = 240U,
  HEIGHT = 320U,
  PITCH = WIDTH / 8U,
  FRAME_BYTES = PITCH * HEIGHT,
  BAND_ROWS = 16U,

  PSR = 0x00U,
  PWR = 0x01U,
  POWER_OFF = 0x02U,
  POWER_ON = 0x04U,
  OLD_IMAGE = 0x10U,
  REFRESH = 0x12U,
  NEW_IMAGE = 0x13U,
  LUT = 0x20U,
  PLL = 0x30U,
  CDI = 0x50U,
  RESOLUTION = 0x61U,
  VDCS = 0x82U,
  PARTIAL_WINDOW = 0x90U,
  PARTIAL_IN = 0x91U,
  PARTIAL_OUT = 0x92U,
  CCSET = 0xE0U,
  TSSET = 0xE5U,
};

struct uc8253_state {
  const struct pbl_display *disp;
  bool rotated;
  bool powered;
  bool traded;
};

struct uc8253 {
  struct pbl_display disp;
  struct pbl_spi_dev spi;
  struct pbl_gpio dc, busy, sd_select, radio_select;
  struct uc8253_state *state;
  uint8_t *target;
};

static struct epd_fast s_fast;
static uint8_t s_mono_counts[4U * FRAME_BYTES];
PBL_THREAD_STACK_DEFINE(s_fast_stack, 2048);

static const struct uc8253 *prv_panel(const struct pbl_display *disp) {
  return PBL_CONTAINER_OF(disp, const struct uc8253, disp);
}

static int prv_send(const struct uc8253 *panel, uint8_t cmd, const uint8_t *data, size_t len) {
  int ret = pbl_gpio_set(&panel->dc, false);
  if (!ret) {
    ret = pbl_spi_write(&panel->spi, &cmd, 1U);
  }
  if (!ret && len) {
    ret = pbl_gpio_set(&panel->dc, true);
    if (!ret) {
      ret = pbl_spi_write(&panel->spi, data, len);
    }
  }
  return ret;
}

static int prv_wait(const struct uc8253 *panel, unsigned poll_ms) {
  return PBL_POLL_SLEEP_MS(pbl_gpio_get(&panel->busy) == 0, poll_ms, 5000U);
}

static int prv_window(const struct uc8253 *panel, uint16_t y0, uint16_t y1) {
  const uint8_t bounds[] = {
    0U, WIDTH - 1U, (uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1, 1U
  };
  int ret = prv_send(panel, PARTIAL_IN, nullptr, 0U);
  if (!ret) {
    ret = prv_send(panel, PARTIAL_WINDOW, bounds, sizeof(bounds));
  }
  return ret;
}

static int prv_full_clean_start(void *ctx, const struct epd_fast_plan *plan) {
  const struct uc8253 *panel = ctx;
  int ret = prv_wait(panel, 5U);
  if (!ret) {
    ret = prv_send(panel, PSR, (uint8_t[]){0x1EU, 0x0DU}, 2U);
  }
  if (!ret) {
    panel->state->traded = false;
    pbl_sleep_ms(10U);
    ret = prv_wait(panel, 5U);
  }
  if (!ret) {
    ret = prv_send(panel, PSR, (uint8_t[]){0x1FU, 0x0DU}, 2U);
  }
  if (!ret) {
    ret = prv_send(panel, RESOLUTION, (uint8_t[]){WIDTH, HEIGHT >> 8, HEIGHT & 0xFFU}, 3U);
  }
  if (!ret) {
    ret = prv_send(panel, POWER_ON, nullptr, 0U);
  }
  if (!ret) {
    ret = prv_wait(panel, 5U);
  }
  if (!ret) {
    ret = prv_send(panel, CCSET, (uint8_t[]){0x00U}, 1U);
  }
  if (!ret) {
    ret = prv_send(panel, CDI, (uint8_t[]){0x97U}, 1U);
  }

  uint8_t band[BAND_ROWS * PITCH];
  for (unsigned pl = 0; pl < 2U && !ret; ++pl) {
    ret = prv_send(panel, pl ? NEW_IMAGE : OLD_IMAGE, nullptr, 0U);
    if (!ret) {
      ret = pbl_gpio_set(&panel->dc, true);
    }
    for (uint16_t y = 0; y < HEIGHT && !ret; y = (uint16_t)(y + BAND_ROWS)) {
      const uint16_t rows = (uint16_t)PBL_MIN((unsigned)BAND_ROWS, (unsigned)(HEIGHT - y));
      epd_fast_plan_emit_binary_band(plan, y, rows, band);
      ret = pbl_spi_write(&panel->spi, band, (size_t)rows * PITCH);
    }
  }
  if (!ret) {
    ret = prv_send(panel, REFRESH, nullptr, 0U);
  }
  return ret;
}

static int prv_full_clean_wait(void *ctx) {
  const struct uc8253 *panel = ctx;
  pbl_sleep_ms(10U);
  int ret = prv_wait(panel, 10U);
  if (!ret) {
    ret = prv_send(panel, POWER_OFF, nullptr, 0U);
  }
  if (!ret) {
    ret = prv_wait(panel, 5U);
  }
  panel->state->powered = false;
  panel->state->traded = false;
  return ret;
}

static int prv_enter_fast(void *ctx, uint8_t frame_rate, uint8_t strength) {
  const struct uc8253 *panel = ctx;
  (void)strength;
  static const uint8_t pwr[] = {0x03U, 0x10U, 0x3FU, 0x3FU, 0x00U};
  static const uint8_t psr[] = {0x3FU, 0x0DU};

  int ret = prv_wait(panel, 5U);
  if (!ret) {
    ret = prv_send(panel, PSR, (uint8_t[]){0x1EU, 0x0DU}, 2U);
  }
  if (!ret) {
    panel->state->traded = false;
    pbl_sleep_ms(10U);
    ret = prv_wait(panel, 5U);
  }
  if (!ret) {
    ret = prv_send(panel, PSR, psr, sizeof(psr));
  }
  if (!ret) {
    ret = prv_send(panel, RESOLUTION, (uint8_t[]){WIDTH, HEIGHT >> 8, HEIGHT & 0xFFU}, 3U);
  }
  if (!ret) {
    ret = prv_send(panel, CDI, (uint8_t[]){0xD7U}, 1U);
  }
  if (!ret) {
    ret = prv_send(panel, CCSET, (uint8_t[]){0x02U}, 1U);
  }
  if (!ret) {
    ret = prv_send(panel, TSSET, (uint8_t[]){0x79U}, 1U);
  }
  if (!ret) {
    ret = prv_send(panel, PWR, pwr, sizeof(pwr));
  }
  bool pon_ok = false;
  if (!ret) {
    ret = prv_send(panel, POWER_ON, nullptr, 0U);
  }
  if (!ret) {
    ret = prv_wait(panel, 2U);
    pon_ok = (ret == 0);
  }
  if (!ret) {
    /* Reload PSR (REG=1), VCOM, PLL, and 2-frame LUTs once after POWER_ON. */
    ret = prv_send(panel, PSR, psr, sizeof(psr));
  }
  if (!ret) {
    ret = prv_send(panel, VDCS, (uint8_t[]){0x0BU}, 1U);
  }
  if (!ret) {
    ret = prv_send(panel, PLL, &frame_rate, 1U);
  }
  for (unsigned i = 0; i < 5U && !ret; ++i) {
    /* VCOM (0) and KW (2) are 56 B; WW (1), WK (3), KK (4) are 42 B on GDEQ031T10. */
    uint8_t lut[56] = {0};
    const uint8_t rail = (i == 2U) ? 2U : ((i == 3U) ? 1U : 0U);
    const size_t len = (i == 0U || i == 2U) ? 56U : 42U;
    lut[0] = 1U;
    lut[1] = rail ? (uint8_t)((rail << 6) | 4U) : 4U;
    lut[5] = 1U;
    lut[6] = 1U;
    ret = prv_send(panel, (uint8_t)(LUT + i), lut, len);
  }
  if (ret != 0 && pon_ok) {
    if (prv_send(panel, POWER_OFF, nullptr, 0U) == 0) {
      (void)prv_wait(panel, 2U);
    }
  }
  panel->state->powered = (ret == 0);
  return ret;
}

static int prv_upload_masks(void *ctx, const struct epd_fast_plan *plan, uint16_t y0, uint16_t y1,
                            bool follow) {
  const struct uc8253 *panel = ctx;
  const bool traded = panel->state->traded;
  /* UC8253 swaps internal OLD/NEW planes after every refresh until PSR 0x1E reset. */
  const uint8_t cmds[2] = {traded ? NEW_IMAGE : OLD_IMAGE, traded ? OLD_IMAGE : NEW_IMAGE};
  uint8_t band[BAND_ROWS * PITCH];
  for (unsigned pl = 0; pl < 2U; ++pl) {
    int ret = prv_window(panel, y0, y1);
    if (!ret) {
      ret = prv_send(panel, cmds[pl], nullptr, 0U);
    }
    if (!ret) {
      ret = pbl_gpio_set(&panel->dc, true);
    }
    for (uint16_t y = y0; y <= y1 && !ret; y = (uint16_t)(y + BAND_ROWS)) {
      const uint16_t rows = (uint16_t)PBL_MIN((unsigned)BAND_ROWS, (unsigned)(y1 - y + 1U));
      epd_fast_plan_emit_band(plan, y, rows, follow, pl ? nullptr : band, pl ? band : nullptr);
      ret = pbl_spi_write(&panel->spi, band, (size_t)rows * PITCH);
    }
    const int out = prv_send(panel, PARTIAL_OUT, nullptr, 0U);
    if (ret) {
      return ret;
    }
    if (out) {
      return out;
    }
  }
  return 0;
}

static int prv_scan_once(void *ctx, uint16_t y0, uint16_t y1) {
  const struct uc8253 *panel = ctx;
  int ret = prv_window(panel, y0, y1);
  if (!ret) {
    ret = prv_send(panel, REFRESH, nullptr, 0U);
  }
  if (!ret) {
    (void)PBL_POLL_SLEEP_MS(pbl_gpio_get(&panel->busy) > 0, 1U, 20U);
    ret = prv_wait(panel, 1U);
  }
  const int out = prv_send(panel, PARTIAL_OUT, nullptr, 0U);
  if (!ret) {
    ret = out;
  }
  if (!ret) {
    panel->state->traded = !panel->state->traded;
  }
  return ret;
}

static int prv_leave_fast(void *ctx) {
  const struct uc8253 *panel = ctx;
  int ret = 0;
  if (panel->state->powered) {
    ret = prv_send(panel, POWER_OFF, nullptr, 0U);
    if (!ret) {
      ret = prv_wait(panel, 5U);
    }
    panel->state->powered = false;
  }
  panel->state->traded = false;
  return ret;
}

static const struct epd_fast_ops s_fast_ops = {
  .full_clean_start = prv_full_clean_start,
  .full_clean_wait = prv_full_clean_wait,
  .enter_fast = prv_enter_fast,
  .upload_masks = prv_upload_masks,
  .scan_once = prv_scan_once,
  .analog_power = nullptr,
  .leave_fast = prv_leave_fast,
};

static int prv_init(const struct pbl_display *disp) {
  const struct uc8253 *panel = prv_panel(disp);
  panel->state->disp = disp;

  int ret = pbl_gpio_configure(&panel->sd_select, PBL_GPIO_OUTPUT_INACTIVE);
  if (!ret) {
    ret = pbl_gpio_configure(&panel->radio_select, PBL_GPIO_OUTPUT_INACTIVE);
  }
  if (!ret) {
    ret = pbl_gpio_configure(&panel->dc, PBL_GPIO_OUTPUT_INACTIVE);
  }
  if (!ret) {
    ret = pbl_gpio_configure(&panel->busy, PBL_GPIO_INPUT);
  }
  if (!ret) {
    ret = pbl_spi_setup(&panel->spi);
  }
  if (ret != 0) {
    PBL_LOG_ERR("Display setup failed (%d)", ret);
    return ret;
  }

  static const struct epd_fast_gray_config mono_cfg = {
    .dose = {{0, 2, 4, 7}, {4, 0, 1, 6}, {4, 1, 0, 5}, {7, 3, 2, 0}},
    .hold_mask = EPD_FAST_HOLD_DEFAULT,
    .retarget_percent = 100U,
    .history_mode = 0U,
    .pair_hold = false,
    .no_trailing_hold = true,
    .mono_black_pulses = 5U,
    .mono_white_pulses = 5U,
    .mono_turn_extra = 2U,
  };
  const struct epd_fast_config cfg = {
    .name = "uc8253",
    .mode = EPD_FAST_PLAN_MONO_FULL,
    .format = PBL_DISPLAY_FORMAT_MONO,
    .width = WIDTH,
    .height = HEIGHT,
    .align_rows = 1U,
    .frame_rate = 0x09U,
    .strength = 0U,
    .min_pair_period_ms = 30U,
    .idle_off_ms = 750U,
    .full_hold_upload = false,
    .ram_volatile = true,
    .clean_after_scans = 0U,
    .idle_clean_scans = 36U,
    .idle_clean_ms = 2500U,
    .clean_interval_s = 0U,
    .gray_cfg = &mono_cfg,
    .buffers =
        {
          .target = panel->target,
          .mono_counts = s_mono_counts,
        },
    .ops = &s_fast_ops,
    .ops_ctx = (void *)panel,
    .thread_stack = s_fast_stack,
    .thread_stack_size = sizeof(s_fast_stack),
  };
  return epd_fast_init(&s_fast, &cfg);
}

static int prv_enable(const struct pbl_display *disp) {
  (void)disp;
  epd_fast_invalidate(&s_fast);
  return 0;
}

static int prv_disable(const struct pbl_display *disp) {
  (void)disp;
  epd_fast_drain(&s_fast, 3000U);
  epd_fast_invalidate(&s_fast);
  return 0;
}

static int prv_rotate(const struct pbl_display *disp, bool rotated) {
  struct uc8253_state *state = prv_panel(disp)->state;
  if (state->rotated != rotated) {
    state->rotated = rotated;
    epd_fast_invalidate(&s_fast);
  }
  return 0;
}

static int prv_update(const struct pbl_display *disp, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  const struct uc8253 *panel = prv_panel(disp);
  struct uc8253_state *state = panel->state;
  if (epd_fast_submit(&s_fast, buf, y0, y1, state->rotated)) {
    pbl_display_complete(disp, 0);
    return 0;
  }

  /* Fallback when fast mode is disabled via `epdfast off`. */
  epd_fast_hw_lock(&s_fast);
  uint8_t row_msb[PITCH];
  for (uint16_t y = 0; y < HEIGHT; ++y) {
    const uint16_t sy = state->rotated ? (uint16_t)(HEIGHT - 1U - y) : y;
    const uint8_t *src = buf->data + (uint32_t)sy * buf->pitch;
    for (uint16_t bx = 0; bx < PITCH; ++bx) {
      if (!state->rotated) {
        uint8_t v = src[bx];
        v = (uint8_t)(((v & 0xF0U) >> 4) | ((v & 0x0FU) << 4));
        v = (uint8_t)(((v & 0xCCU) >> 2) | ((v & 0x33U) << 2));
        v = (uint8_t)(((v & 0xAAU) >> 1) | ((v & 0x55U) << 1));
        row_msb[bx] = v;
      } else {
        row_msb[bx] = src[PITCH - 1U - bx];
      }
    }
    epd_fast_plan_store_row_1bpp(&s_fast.plan, y, row_msb);
  }
  int ret = prv_full_clean_start((void *)panel, &s_fast.plan);
  if (!ret) {
    ret = prv_full_clean_wait((void *)panel);
  }
  epd_fast_hw_unlock(&s_fast);
  if (ret == 0) {
    pbl_display_complete(disp, 0);
  }
  return ret;
}

static bool prv_animates(const struct pbl_display *disp) {
  (void)disp;
  return epd_fast_enabled(&s_fast);
}

static const struct pbl_display_ops s_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
  .set_rotated = prv_rotate,
  .update = prv_update,
  .animates = prv_animates,
};

#define PBL_DISPLAY_UC8253_DEFINE(sym, name, bus, cs, hz, dc_pin, busy_pin, sd, radio, w, h)    \
  static_assert((w) == WIDTH && (h) == HEIGHT, "GDEQ031T10 geometry");                          \
  static struct uc8253_state sym##_state;                                                       \
  static uint8_t sym##_target[(w) / 8 * (h)];                                                   \
  PBL_DISPLAY_STATE_DEFINE(sym);                                                                \
  PBL_DEVICE_INSTANCE(sym, struct uc8253, struct pbl_display, disp) {                           \
    .disp =                                                                                     \
        PBL_DISPLAY_INIT(sym, name, &(bus)->dev, &s_ops, w, h, PBL_DISPLAY_FORMAT_MONO, false), \
    .spi = PBL_SPI_DEV(bus, cs, hz, 0), .dc = dc_pin, .busy = busy_pin, .sd_select = sd,        \
    .radio_select = radio, .state = &sym##_state, .target = sym##_target,                       \
  }

#include PBL_DT_INSTANCES(ultrachip_uc8253)
