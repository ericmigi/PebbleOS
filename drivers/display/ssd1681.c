/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/display.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/spi.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

enum {
  WIDTH = 200,
  HEIGHT = 200,
  PITCH = WIDTH / 8,
  FRAME_BYTES = PITCH * HEIGHT,
  POLL_MS = 10,
  TIMEOUT_MS = 5000,
  PARTIAL_LIMIT = 5,
  ANIMATED_FRAME_INTERVAL_MS = 2000,
  PARTIAL_AGE_MS = 5 * 60 * 1000,
  FULL_CHANGE_PIXELS = WIDTH * HEIGHT / 4,
  WAVEFORM_FULL = 0xf7,
  WAVEFORM_PARTIAL = 0xfc,
  WAVEFORM_POWER_OFF = 0x83,

  DRIVER_OUTPUT = 0x01,
  DEEP_SLEEP = 0x10,
  DATA_ENTRY = 0x11,
  SOFTWARE_RESET = 0x12,
  TEMPERATURE_SENSOR = 0x18,
  ACTIVATE = 0x20,
  UPDATE_CONTROL = 0x22,
  NEW_IMAGE = 0x24,
  OLD_IMAGE = 0x26,
  BORDER = 0x3c,
  X_WINDOW = 0x44,
  Y_WINDOW = 0x45,
  X_CURSOR = 0x4e,
  Y_CURSOR = 0x4f,
};

struct ssd1681_window {
  uint8_t x0, x1; // Inclusive byte columns.
  uint8_t y0, y1;
};

static const struct ssd1681_window s_full_window = {0, PITCH - 1, 0, HEIGHT - 1};

struct ssd1681_state {
  struct pbl_delayed_work poll;
  const struct pbl_display *disp;
  unsigned elapsed_ms;
  unsigned partials;
  int sync_status;
  uint64_t last_full_ms;
  uint64_t last_frame_ms;
  bool watchface;
  bool pending_watchface;
  bool partial;
  bool valid;
  bool initialized;
  bool power_off_after_refresh;
  bool rotated;
  struct ssd1681_window window;
  uint8_t shown[FRAME_BYTES];
  uint8_t next[FRAME_BYTES];
};

struct ssd1681 {
  struct pbl_display disp;
  struct pbl_spi_dev spi;
  struct pbl_gpio dc;
  struct pbl_gpio reset;
  struct pbl_gpio busy;
  struct ssd1681_state *state;
};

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

static int prv_controller_init(const struct ssd1681 *panel) {
  int ret = pbl_gpio_set(&panel->reset, true);
  pbl_sleep_ms(10);
  if (!ret) {
    ret = pbl_gpio_set(&panel->reset, false);
  }
  pbl_sleep_ms(10);
  if (!ret) {
    ret = prv_send(panel, SOFTWARE_RESET, NULL, 0);
  }
  pbl_sleep_ms(10);
  if (!ret) {
    ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&panel->busy) == 0, POLL_MS, TIMEOUT_MS);
  }
  if (!ret) {
    ret = prv_send(panel, DRIVER_OUTPUT, (uint8_t[]){HEIGHT - 1, 0, 0}, 3);
  }
  if (!ret) {
    ret = prv_send(panel, BORDER, (uint8_t[]){0x05}, 1);
  }
  if (!ret) {
    ret = prv_send(panel, TEMPERATURE_SENSOR, (uint8_t[]){0x80}, 1);
  }
  if (!ret) {
    ret = prv_send(panel, DATA_ENTRY, (uint8_t[]){0x03}, 1);
  }
  return ret;
}

static int prv_set_window(const struct ssd1681 *panel, const struct ssd1681_window *w) {
  int ret = prv_send(panel, X_WINDOW, (uint8_t[]){w->x0, w->x1}, 2);
  if (!ret) {
    ret = prv_send(panel, Y_WINDOW, (uint8_t[]){w->y0, 0, w->y1, 0}, 4);
  }
  return ret;
}

static int prv_write_plane(const struct ssd1681 *panel, const struct ssd1681_window *w, uint8_t cmd,
                           const uint8_t *image) {
  int ret = prv_send(panel, X_CURSOR, &w->x0, 1);
  if (!ret) {
    ret = prv_send(panel, Y_CURSOR, (uint8_t[]){w->y0, 0}, 2);
  }
  if (ret) {
    return ret;
  }

  const size_t row_bytes = w->x1 - w->x0 + 1U;
  if (row_bytes == PITCH) {
    return prv_send(panel, cmd, image + w->y0 * PITCH, (w->y1 - w->y0 + 1U) * PITCH);
  }

  ret = prv_send(panel, cmd, NULL, 0);
  if (!ret) {
    ret = pbl_gpio_set(&panel->dc, true);
  }
  for (unsigned y = w->y0; y <= w->y1 && !ret; ++y) {
    ret = pbl_spi_write(&panel->spi, image + y * PITCH + w->x0, row_bytes);
  }
  return ret;
}

static int prv_start_waveform(const struct ssd1681 *panel, uint8_t waveform) {
  int ret = prv_send(panel, UPDATE_CONTROL, &waveform, 1);
  return ret ? ret : prv_send(panel, ACTIVATE, NULL, 0);
}

static void prv_poll(struct pbl_work *work) {
  struct ssd1681_state *state = PBL_CONTAINER_OF(work, struct ssd1681_state, poll.work);
  const struct ssd1681 *panel = prv_panel(state->disp);
  int ret = pbl_gpio_get(&panel->busy);
  if (ret > 0 && state->elapsed_ms < TIMEOUT_MS) {
    state->elapsed_ms += POLL_MS;
    (void)pbl_delayed_work_schedule(&pbl_sys_workq, &state->poll, PBL_MSEC(POLL_MS));
    return;
  }
  if (ret > 0) {
    ret = -ETIMEDOUT;
  }
  if (ret == 0 && state->power_off_after_refresh) {
    state->power_off_after_refresh = false;
    // Rebase both RAM planes only after the new pixels have settled.
    ret = prv_write_plane(panel, &state->window, OLD_IMAGE, state->next);
    if (!ret) {
      ret = prv_write_plane(panel, &state->window, NEW_IMAGE, state->next);
    }
    // Turn off the analog supply even if syncing the frame failed.
    const int power_ret = prv_start_waveform(panel, WAVEFORM_POWER_OFF);
    if (!power_ret) {
      state->sync_status = ret;
      state->elapsed_ms = POLL_MS;
      (void)pbl_delayed_work_schedule(&pbl_sys_workq, &state->poll, PBL_MSEC(POLL_MS));
      return;
    }
    ret = ret ? ret : power_ret;
  }
  if (!ret) {
    ret = state->sync_status;
  }
  state->valid = ret == 0;
  // Enter Deep Sleep Mode 1 (retains panel SRAM) and wake via HW reset on the next update.
  state->initialized = false;
  if (state->valid) {
    (void)prv_send(panel, DEEP_SLEEP, (uint8_t[]){0x01}, 1);
    memcpy(state->shown, state->next, FRAME_BYTES);
    state->watchface = state->pending_watchface;
    state->last_frame_ms = pbl_uptime_ms();
    if (state->partial) {
      ++state->partials;
    } else {
      state->partials = 0;
      state->last_full_ms = pbl_uptime_ms();
    }
  }
  pbl_display_complete(state->disp, ret);
}

static int prv_init(const struct pbl_display *disp) {
  const struct ssd1681 *panel = prv_panel(disp);
  panel->state->disp = disp;
  pbl_delayed_work_init(&panel->state->poll, prv_poll);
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
  return ret;
}

static int prv_rotate(const struct pbl_display *disp, bool rotated) {
  prv_panel(disp)->state->rotated = rotated;
  return 0;
}

static int prv_forget(const struct pbl_display *disp) {
  prv_panel(disp)->state->valid = false;
  return 0;
}

static void prv_pack(const struct pbl_display_buffer *buf, struct ssd1681_state *state) {
  // Keep ordered dithering anchored to the panel so unchanged pixels stay unchanged.
  static const uint8_t bayer[4][4] = {
    {0, 8, 2, 10},
    {12, 4, 14, 6},
    {3, 11, 1, 9},
    {15, 7, 13, 5},
  };
  for (unsigned y = 0; y < HEIGHT; ++y) {
    const unsigned sy = state->rotated ? HEIGHT - 1 - y : y;
    for (unsigned col = 0; col < PITCH; ++col) {
      uint8_t packed = 0;
      for (unsigned bit = 0; bit < 8; ++bit) {
        const unsigned x = col * 8 + bit;
        const unsigned sx = state->rotated ? WIDTH - 1 - x : x;
        const uint8_t pixel = buf->data[sy * buf->pitch + sx];
        const unsigned luma = 54 * ((pixel >> 4) & 3) + 183 * ((pixel >> 2) & 3) + 19 * (pixel & 3);
        if (luma * 16 > (unsigned)bayer[y % 4][x % 4] * 768) {
          packed |= 0x80U >> bit;
        }
      }
      state->next[y * PITCH + col] = packed;
    }
  }
}

static int prv_update(const struct pbl_display *disp, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  const struct ssd1681 *panel = prv_panel(disp);
  struct ssd1681_state *state = panel->state;
  prv_pack(buf, state);

  // Derive the physical window from the packed image, including any rotation or dithering.
  struct ssd1681_window window = {PITCH - 1, 0, HEIGHT - 1, 0};
  unsigned changed = 0;
  if (state->valid) {
    for (unsigned y = 0; y < HEIGHT && changed < FULL_CHANGE_PIXELS; ++y) {
      for (unsigned x = 0; x < PITCH; ++x) {
        const unsigned i = y * PITCH + x;
        const unsigned difference = state->shown[i] ^ state->next[i];
        if (difference) {
          window.x0 = PBL_MIN(window.x0, x);
          window.x1 = PBL_MAX(window.x1, x);
          window.y0 = PBL_MIN(window.y0, y);
          window.y1 = y;
          changed += __builtin_popcount(difference);
        }
      }
    }
    if (changed == 0) {
      pbl_display_complete(disp, 0);
      return 0;
    }
  }

  const uint64_t now = pbl_uptime_ms();
  // A ticking or animated face can exhaust the count in seconds. Keep the age limit
  // and clean on transitions, with the vendor's short count for other refreshes.
  const bool animating = buf->continuous && state->watchface &&
                         now - state->last_frame_ms < ANIMATED_FRAME_INTERVAL_MS;
  const bool partial = state->valid && state->watchface == buf->continuous &&
                       (animating || state->partials < PARTIAL_LIMIT) &&
                       changed < FULL_CHANGE_PIXELS && now - state->last_full_ms < PARTIAL_AGE_MS;
  state->window = partial ? window : s_full_window;
  int ret = state->initialized ? 0 : prv_controller_init(panel);
  if (!ret) {
    ret = prv_set_window(panel, &state->window);
  }
  if (!ret && !partial) {
    ret = prv_write_plane(panel, &state->window, OLD_IMAGE, state->next);
  }
  if (!ret) {
    ret = prv_write_plane(panel, &state->window, NEW_IMAGE, state->next);
  }
  if (!ret) {
    ret = prv_start_waveform(panel, partial ? WAVEFORM_PARTIAL : WAVEFORM_FULL);
  }
  if (ret) {
    state->valid = state->initialized = false;
    return ret;
  }
  state->partial = partial;
  state->pending_watchface = buf->continuous;
  state->sync_status = 0;
  state->power_off_after_refresh = partial;
  state->elapsed_ms = POLL_MS;
  (void)pbl_delayed_work_schedule(&pbl_sys_workq, &state->poll, PBL_MSEC(POLL_MS));
  return 0;
}

static int prv_clear(const struct pbl_display *disp) {
  const struct ssd1681 *panel = prv_panel(disp);
  struct ssd1681_state *state = panel->state;
  int ret = state->initialized ? 0 : prv_controller_init(panel);

  if (!ret) {
    ret = prv_set_window(panel, &s_full_window);
  }

  // Run the factory waveform over both polarities to clear retained content.
  for (unsigned pass = 0; pass < 2 && !ret; ++pass) {
    memset(state->next, pass ? 0xff : 0x00, FRAME_BYTES);
    ret = prv_write_plane(panel, &s_full_window, OLD_IMAGE, state->next);
    if (!ret) {
      ret = prv_write_plane(panel, &s_full_window, NEW_IMAGE, state->next);
    }
    if (!ret) {
      ret = prv_start_waveform(panel, WAVEFORM_FULL);
    }
    if (!ret) {
      pbl_sleep_ms(POLL_MS);
      ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&panel->busy) == 0, POLL_MS, TIMEOUT_MS);
    }
  }
  // The next compositor submission repaints the whole panel.
  state->valid = false;
  state->initialized = false;
  if (ret == 0) {
    (void)prv_send(panel, DEEP_SLEEP, (uint8_t[]){0x01}, 1);
  }
  return ret;
}

static const struct pbl_display_ops s_ops = {
  .init = prv_init,
  .enable = prv_forget,
  .disable = prv_forget,
  .set_rotated = prv_rotate,
  .update = prv_update,
  .clear = prv_clear,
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
