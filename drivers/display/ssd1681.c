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
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

/*
 * SAFETY: Never send command 0x30 (waveform OTP program). All fast waveforms
 * load volatile LUTs via command 0x32 only, within datasheet gate/source bounds.
 */
enum {
  WIDTH = 200,
  HEIGHT = 200,
  PITCH = WIDTH / 8,
  FRAME_BYTES = PITCH * HEIGHT,
  BAND_ROWS = 16,
  LUT_BYTES = 153,
  POLL_FULL_MS = 10,
  POLL_FAST_MS = 1,
  POLL_POWER_MS = 2,
  TIMEOUT_MS = 5000,

  WAVEFORM_FULL = 0xF7,
  WAVEFORM_ANALOG_ON = 0xC0,
  WAVEFORM_FAST_SCAN = 0x0C,
  WAVEFORM_ANALOG_OFF = 0x03,

  CMD_DRIVER_OUTPUT = 0x01,
  CMD_GATE_VOLTAGE = 0x03,
  CMD_SOURCE_VOLTAGE = 0x04,
  CMD_DEEP_SLEEP = 0x10,
  CMD_DATA_ENTRY = 0x11,
  CMD_SOFTWARE_RESET = 0x12,
  CMD_TEMPERATURE_SENSOR = 0x18,
  CMD_ACTIVATE = 0x20,
  CMD_UPDATE_CONTROL = 0x22,
  CMD_NEW_IMAGE = 0x24,
  CMD_OLD_IMAGE = 0x26,
  CMD_VCOM = 0x2C,
  CMD_WRITE_LUT = 0x32,
  CMD_DISPLAY_OPTION = 0x37,
  CMD_BORDER = 0x3C,
  CMD_END_OPTION = 0x3F,
  CMD_X_WINDOW = 0x44,
  CMD_Y_WINDOW = 0x45,
  CMD_X_CURSOR = 0x4E,
  CMD_Y_CURSOR = 0x4F,
};

/*
 * Stock SSD1681 partial LUT package (bytes 0..152 = LUT, 153..158 = EOPT, gate,
 * source[3], VCOM). Patched at enter_fast() for 1-frame mixed explicit-mask scans:
 *   LUT0 (RED=0, BW=0) = HOLD (0 V)
 *   LUT1 (RED=0, BW=1) = WHITE (VSL)
 *   LUT2 (RED=1, BW=0) = BLACK (VSH1)
 *   LUT3 (RED=1, BW=1) = HOLD (0 V)
 */
static const uint8_t s_partial_pkg[159] = {
  0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x80, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x22, 0x22, 0x22, 0x22, 0x22, 0x22, 0x00, 0x00, 0x00, 0x02, 0x17, 0x41, 0xB0, 0x32, 0x28,
};

/*
 * Kept compact (<= 10096 B) so dt_display_state fits in the ESP32 BLE exchange
 * BSS bank on Watchy v1 with zero kernel heap cost.
 */
struct ssd1681_state {
  const struct pbl_display *disp;
  bool rotated;
  bool analog_on;
#ifdef CONFIG_DISPLAY_SSD1681_MONO_TILED
  uint8_t target_1bpp[FRAME_BYTES];
  uint8_t active_1bpp[FRAME_BYTES];
#else
  uint8_t target_2bpp[EPD_FAST_GRAY2BPP_BYTES(WIDTH, HEIGHT)];
#endif
};

struct ssd1681 {
  struct pbl_display disp;
  struct pbl_spi_dev spi;
  struct pbl_gpio dc;
  struct pbl_gpio reset;
  struct pbl_gpio busy;
  struct ssd1681_state *state;
};

#ifdef CONFIG_DISPLAY_SSD1681_MONO_TILED
static uint8_t s_tile_rem[EPD_FAST_TILED_REM_BYTES(WIDTH, HEIGHT)];
PBL_THREAD_STACK_DEFINE(s_fast_stack, 1408);
#elif CONFIG_DISPLAY_SSD1681_POOL_SLOTS > 0
static epd_fast_pixel_t s_pool_pixels[EPD_FAST_POOL_PIXELS(CONFIG_DISPLAY_SSD1681_POOL_SLOTS)];
static uint8_t s_tile_map[EPD_FAST_POOL_TILES(WIDTH, HEIGHT)];
static uint8_t s_pool_free[CONFIG_DISPLAY_SSD1681_POOL_SLOTS];
PBL_THREAD_STACK_DEFINE(s_fast_stack, 1536);
#else
static epd_fast_pixel_t s_full_pixels[WIDTH * HEIGHT];
static uint8_t s_full_active[FRAME_BYTES];
static epd_fast_history_t s_full_history[WIDTH * HEIGHT];
PBL_THREAD_STACK_DEFINE(s_fast_stack, 3072);
#endif

static struct epd_fast s_fast;
static uint8_t s_band[BAND_ROWS * PITCH];

static const struct ssd1681 *prv_panel(const struct pbl_display *disp) {
  return PBL_CONTAINER_OF(disp, const struct ssd1681, disp);
}

static int prv_send(const struct ssd1681 *panel, uint8_t cmd, const uint8_t *data, size_t len) {
  int ret = pbl_gpio_set(&panel->dc, false);
  if (!ret) {
    ret = pbl_spi_write(&panel->spi, &cmd, 1);
  }
  if (!ret && len) {
    ret = pbl_gpio_set(&panel->dc, true);
    if (!ret) {
      ret = pbl_spi_write(&panel->spi, data, len);
    }
  }
  return ret;
}

static int prv_wait_busy(const struct ssd1681 *panel, unsigned poll_ms) {
  return PBL_POLL_SLEEP_MS(pbl_gpio_get(&panel->busy) == 0, poll_ms, TIMEOUT_MS);
}

static int prv_controller_reset(const struct ssd1681 *panel) {
  int ret = pbl_gpio_set(&panel->reset, true);
  pbl_sleep_ms(10);
  if (!ret) {
    ret = pbl_gpio_set(&panel->reset, false);
  }
  pbl_sleep_ms(10);
  if (!ret) {
    ret = prv_wait_busy(panel, POLL_FULL_MS);
  }
  if (!ret) {
    ret = prv_send(panel, CMD_SOFTWARE_RESET, nullptr, 0);
  }
  pbl_sleep_ms(10);
  if (!ret) {
    ret = prv_wait_busy(panel, POLL_FULL_MS);
  }
  if (!ret) {
    ret = prv_send(panel, CMD_DRIVER_OUTPUT, (uint8_t[]){HEIGHT - 1, 0, 0}, 3);
  }
  if (!ret) {
    ret = prv_send(panel, CMD_DATA_ENTRY, (uint8_t[]){0x03}, 1);
  }
  if (!ret) {
    ret = prv_send(panel, CMD_X_WINDOW, (uint8_t[]){0, PITCH - 1}, 2);
  }
  if (!ret) {
    ret = prv_send(panel, CMD_Y_WINDOW, (uint8_t[]){0, 0, HEIGHT - 1, 0}, 4);
  }
  if (!ret) {
    ret = prv_send(panel, CMD_TEMPERATURE_SENSOR, (uint8_t[]){0x80}, 1);
  }
  return ret;
}

static int prv_set_cursor(const struct ssd1681 *panel, uint16_t y0) {
  int ret = prv_send(panel, CMD_X_CURSOR, (uint8_t[]){0}, 1);
  if (!ret) {
    ret = prv_send(panel, CMD_Y_CURSOR, (uint8_t[]){(uint8_t)y0, 0}, 2);
  }
  return ret;
}

static int prv_activate(const struct ssd1681 *panel, uint8_t waveform, unsigned poll_ms) {
  int ret = prv_send(panel, CMD_UPDATE_CONTROL, &waveform, 1);
  if (!ret) {
    ret = prv_send(panel, CMD_ACTIVATE, nullptr, 0);
  }
  if (!ret) {
    pbl_busy_wait_us(100);
    ret = prv_wait_busy(panel, poll_ms);
  }
  return ret;
}

static int prv_stream_binary_plane(const struct ssd1681 *panel, uint8_t cmd,
                                   const struct epd_fast_plan *plan) {
  int ret = prv_set_cursor(panel, 0);
  if (!ret) {
    ret = prv_send(panel, cmd, nullptr, 0);
  }
  if (!ret) {
    ret = pbl_gpio_set(&panel->dc, true);
  }
  for (uint16_t y = 0; y < HEIGHT && !ret; y = (uint16_t)(y + BAND_ROWS)) {
    const uint16_t rows = (uint16_t)PBL_MIN((unsigned)BAND_ROWS, (unsigned)(HEIGHT - y));
    epd_fast_plan_emit_binary_band(plan, y, rows, s_band);
    ret = pbl_spi_write(&panel->spi, s_band, (size_t)rows * PITCH);
  }
  return ret;
}

static int prv_full_clean_start(void *ctx, const struct epd_fast_plan *plan) {
  const struct ssd1681 *panel = ctx;
  int ret = prv_controller_reset(panel);
  if (!ret) {
    ret = prv_send(panel, CMD_BORDER, (uint8_t[]){0x05}, 1);
  }
  if (!ret) {
    ret = prv_stream_binary_plane(panel, CMD_OLD_IMAGE, plan);
  }
  if (!ret) {
    ret = prv_stream_binary_plane(panel, CMD_NEW_IMAGE, plan);
  }
  if (!ret) {
    const uint8_t wf = WAVEFORM_FULL;
    ret = prv_send(panel, CMD_UPDATE_CONTROL, &wf, 1);
  }
  if (!ret) {
    ret = prv_send(panel, CMD_ACTIVATE, nullptr, 0);
  }
  return ret;
}

static int prv_full_clean_wait(void *ctx) {
  const struct ssd1681 *panel = ctx;
  struct ssd1681_state *state = panel->state;
  pbl_sleep_ms(10);
  const int ret = prv_wait_busy(panel, POLL_FULL_MS);
  state->analog_on = false;
  if (!ret) {
    (void)prv_send(panel, CMD_DEEP_SLEEP, (uint8_t[]){0x01}, 1);
  }
  return ret;
}

static int prv_enter_fast(void *ctx, uint8_t frame_rate, uint8_t strength) {
  const struct ssd1681 *panel = ctx;
  struct ssd1681_state *state = panel->state;
  static const uint8_t vsl[4] = {0x32, 0x2A, 0x22, 0x1A};

  int ret = prv_controller_reset(panel);
  if (ret) {
    return ret;
  }

  uint8_t lut[LUT_BYTES];
  memcpy(lut, s_partial_pkg, sizeof(lut));
  lut[1] = 0;
  lut[37] = 0;
  lut[60] = 0;
  lut[68] = 0;
  lut[144] = (uint8_t)((lut[144] & 0xF8U) | (frame_rate & 0x07U));

  ret = prv_send(panel, CMD_WRITE_LUT, lut, sizeof(lut));
  if (!ret) {
    ret = prv_wait_busy(panel, POLL_POWER_MS);
  }
  if (!ret) {
    ret = prv_send(panel, CMD_END_OPTION, &s_partial_pkg[153], 1);
  }
  if (!ret) {
    ret = prv_send(panel, CMD_GATE_VOLTAGE, &s_partial_pkg[154], 1);
  }
  if (!ret) {
    uint8_t src[3] = {s_partial_pkg[155], s_partial_pkg[156], vsl[strength & 3U]};
    ret = prv_send(panel, CMD_SOURCE_VOLTAGE, src, sizeof(src));
  }
  if (!ret) {
    ret = prv_send(panel, CMD_VCOM, &s_partial_pkg[158], 1);
  }
  if (!ret) {
    /* Disable automatic RAM ping-pong so untouched rows remain 0 in both planes. */
    static const uint8_t pingpong_off[10] = {0};
    ret = prv_send(panel, CMD_DISPLAY_OPTION, pingpong_off, sizeof(pingpong_off));
  }
  if (!ret) {
    ret = prv_send(panel, CMD_BORDER, (uint8_t[]){0x80}, 1);
  }
  if (!ret) {
    ret = prv_activate(panel, WAVEFORM_ANALOG_ON, POLL_POWER_MS);
  }
  state->analog_on = (ret == 0);
  return ret;
}

static int prv_stream_mask_plane(const struct ssd1681 *panel, uint8_t cmd,
                                 const struct epd_fast_plan *plan, uint16_t y0, uint16_t y1,
                                 bool follow, bool is_white) {
  int ret = prv_set_cursor(panel, y0);
  if (!ret) {
    ret = prv_send(panel, cmd, nullptr, 0);
  }
  if (!ret) {
    ret = pbl_gpio_set(&panel->dc, true);
  }
  for (uint16_t y = y0; y <= y1 && !ret; y = (uint16_t)(y + BAND_ROWS)) {
    const uint16_t rows = (uint16_t)PBL_MIN((unsigned)BAND_ROWS, (unsigned)(y1 - y + 1U));
    epd_fast_plan_emit_band(plan, y, rows, follow, is_white ? nullptr : s_band,
                            is_white ? s_band : nullptr);
    ret = pbl_spi_write(&panel->spi, s_band, (size_t)rows * PITCH);
  }
  return ret;
}

static int prv_upload_masks(void *ctx, const struct epd_fast_plan *plan, uint16_t y0, uint16_t y1,
                            bool follow) {
  const struct ssd1681 *panel = ctx;
  int ret = prv_stream_mask_plane(panel, CMD_OLD_IMAGE, plan, y0, y1, follow, false);
  if (!ret) {
    ret = prv_stream_mask_plane(panel, CMD_NEW_IMAGE, plan, y0, y1, follow, true);
  }
  return ret;
}

static int prv_scan_once(void *ctx, uint16_t y0, uint16_t y1) {
  const struct ssd1681 *panel = ctx;
  (void)y0;
  (void)y1;
  const uint8_t wf = WAVEFORM_FAST_SCAN;
  int ret = prv_send(panel, CMD_UPDATE_CONTROL, &wf, 1);
  if (!ret) {
    ret = prv_send(panel, CMD_ACTIVATE, nullptr, 0);
  }
  if (!ret) {
    /* 1-frame scan BUSY is ~6.7 ms (FR=7) to ~12 ms (FR=2): yield CPU cleanly. */
    pbl_sleep_ms(6);
    ret = prv_wait_busy(panel, POLL_FAST_MS);
  }
  return ret;
}

static int prv_analog_power(void *ctx, bool on) {
  const struct ssd1681 *panel = ctx;
  struct ssd1681_state *state = panel->state;
  if (state->analog_on == on) {
    return 0;
  }
  int ret = prv_activate(panel, on ? WAVEFORM_ANALOG_ON : WAVEFORM_ANALOG_OFF, POLL_POWER_MS);
  if (!ret) {
    state->analog_on = on;
  }
  return ret;
}

static int prv_leave_fast(void *ctx) {
  const struct ssd1681 *panel = ctx;
  struct ssd1681_state *state = panel->state;
  int ret = 0;
  if (state->analog_on) {
    ret = prv_analog_power(ctx, false);
  }
  state->analog_on = false;
  (void)prv_send(panel, CMD_DEEP_SLEEP, (uint8_t[]){0x01}, 1);
  return ret;
}

static const struct epd_fast_ops s_fast_ops = {
  .full_clean_start = prv_full_clean_start,
  .full_clean_wait = prv_full_clean_wait,
  .enter_fast = prv_enter_fast,
  .upload_masks = prv_upload_masks,
  .scan_once = prv_scan_once,
  .analog_power = prv_analog_power,
  .leave_fast = prv_leave_fast,
};

static int prv_init(const struct pbl_display *disp) {
  const struct ssd1681 *panel = prv_panel(disp);
  struct ssd1681_state *state = panel->state;
  state->disp = disp;

  int ret = pbl_gpio_configure(&panel->dc, PBL_GPIO_OUTPUT_INACTIVE);
  if (!ret) {
    ret = pbl_gpio_configure(&panel->reset, PBL_GPIO_OUTPUT_INACTIVE);
  }
  if (!ret) {
    ret = pbl_gpio_configure(&panel->busy, PBL_GPIO_INPUT);
  }
  if (!ret) {
    ret = pbl_spi_setup(&panel->spi);
  }
  if (ret) {
    return ret;
  }

#ifdef CONFIG_DISPLAY_SSD1681_MONO_TILED
  static const struct epd_fast_gray_config mono_cfg = {
    .dose = {{0, 2, 4, 7}, {4, 0, 1, 6}, {4, 1, 0, 5}, {7, 3, 2, 0}},
    .hold_mask = EPD_FAST_HOLD_DEFAULT,
    .retarget_percent = 100U,
    .history_mode = 0U,
    .pair_hold = false,
    .mono_black_pulses = 8U,
    .mono_white_pulses = 8U,
    .mono_turn_extra = 2U,
  };
#endif

  const struct epd_fast_config cfg = {
    .name = "ssd1681",
#ifdef CONFIG_DISPLAY_SSD1681_MONO_TILED
    .mode = EPD_FAST_PLAN_MONO_TILED,
    .frame_rate = 2,
    .full_hold_upload = false,
    .idle_clean_scans = 36,
    .idle_clean_ms = 2500,
    .gray_cfg = &mono_cfg,
    .buffers =
        {
          .target = state->target_1bpp,
          .active = state->active_1bpp,
          .tile_map = s_tile_rem,
        },
#elif CONFIG_DISPLAY_SSD1681_POOL_SLOTS > 0
    .mode = EPD_FAST_PLAN_GRAY_POOL,
    .pool_slots = CONFIG_DISPLAY_SSD1681_POOL_SLOTS,
    .frame_rate = 7,
    .full_hold_upload = true,
    .idle_clean_scans = 30,
    .idle_clean_ms = 2500,
    .buffers =
        {
          .target = state->target_2bpp,
          .pixels = s_pool_pixels,
          .tile_map = s_tile_map,
          .pool_free = s_pool_free,
        },
#else
    .mode = EPD_FAST_PLAN_GRAY_FULL,
    .frame_rate = 7,
    .full_hold_upload = true,
    .idle_clean_scans = 30,
    .idle_clean_ms = 2500,
    .buffers =
        {
          .target = state->target_2bpp,
          .pixels = s_full_pixels,
          .active = s_full_active,
          .history = s_full_history,
        },
#endif
    .format = PBL_DISPLAY_FORMAT_ARGB2222,
    .width = WIDTH,
    .height = HEIGHT,
    .align_rows = 1,
    .strength = 0,
    .min_pair_period_ms = 30,
    .idle_off_ms = 750,
    .ram_volatile = false,
    .clean_after_scans = 0,
    .clean_interval_s = 0,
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
  struct ssd1681_state *state = prv_panel(disp)->state;
  if (state->rotated != rotated) {
    state->rotated = rotated;
    epd_fast_invalidate(&s_fast);
  }
  return 0;
}

static int prv_update(const struct pbl_display *disp, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  const struct ssd1681 *panel = prv_panel(disp);
  struct ssd1681_state *state = panel->state;
  if (epd_fast_submit(&s_fast, buf, y0, y1, state->rotated)) {
    pbl_display_complete(disp, 0);
    return 0;
  }

  /* Fallback when fast mode is disabled via `epdfast off`. */
  epd_fast_hw_lock(&s_fast);
  for (uint16_t y = 0; y < HEIGHT; ++y) {
    const uint16_t sy = state->rotated ? (uint16_t)(HEIGHT - 1U - y) : y;
    epd_fast_plan_store_row_argb2222(&s_fast.plan, y, buf->data + (uint32_t)sy * buf->pitch,
                                     state->rotated);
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

static int prv_clear(const struct pbl_display *disp) {
  const struct ssd1681 *panel = prv_panel(disp);
  epd_fast_invalidate(&s_fast);
  epd_fast_hw_lock(&s_fast);

  int ret = prv_controller_reset(panel);
  if (!ret) {
    ret = prv_send(panel, CMD_BORDER, (uint8_t[]){0x05}, 1);
  }
  for (unsigned pass = 0; pass < 2 && !ret; ++pass) {
    memset(s_band, pass ? 0xFF : 0x00, sizeof(s_band));
    for (unsigned pl = 0; pl < 2 && !ret; ++pl) {
      ret = prv_set_cursor(panel, 0);
      if (!ret) {
        ret = prv_send(panel, pl ? CMD_NEW_IMAGE : CMD_OLD_IMAGE, nullptr, 0);
      }
      if (!ret) {
        ret = pbl_gpio_set(&panel->dc, true);
      }
      for (uint16_t y = 0; y < HEIGHT && !ret; y = (uint16_t)(y + BAND_ROWS)) {
        const uint16_t rows = (uint16_t)PBL_MIN((unsigned)BAND_ROWS, (unsigned)(HEIGHT - y));
        ret = pbl_spi_write(&panel->spi, s_band, (size_t)rows * PITCH);
      }
    }
    if (!ret) {
      ret = prv_activate(panel, WAVEFORM_FULL, POLL_FULL_MS);
    }
  }
  panel->state->analog_on = false;
  if (!ret) {
    (void)prv_send(panel, CMD_DEEP_SLEEP, (uint8_t[]){0x01}, 1);
  }
  epd_fast_hw_unlock(&s_fast);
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
  .clear = prv_clear,
  .animates = prv_animates,
};

#define PBL_DISPLAY_SSD1681_DEFINE(sym, name, bus, cs, hz, dc_pin, reset_pin, busy_pin)     \
  static struct ssd1681_state sym##_state;                                                  \
  PBL_DISPLAY_STATE_DEFINE(sym);                                                            \
  PBL_DEVICE_INSTANCE(sym, struct ssd1681, struct pbl_display, disp) {                      \
    .disp = PBL_DISPLAY_INIT(sym, name, &(bus)->dev, &s_ops, WIDTH, HEIGHT,                 \
                             PBL_DISPLAY_FORMAT_ARGB2222, false),                           \
    .spi = PBL_SPI_DEV(bus, cs, hz, 0), .dc = dc_pin, .reset = reset_pin, .busy = busy_pin, \
    .state = &sym##_state,                                                                  \
  }

#include PBL_DT_INSTANCES(solomon_ssd1681)
