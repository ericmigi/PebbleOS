/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/display.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/spi.h>
#ifdef CONFIG_BOARD_T_DECK_PRO
#include <pbl/drivers/spi/esp32c3.h>
#endif
#include <pbl/kernel/delay.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/shell/shell.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

PBL_LOG_MODULE_DEFINE(uc8253, LOG_LEVEL_DEBUG);

enum {
  PSR = 0x00,
  POWER_SETTING = 0x01,
  POWER_OFF = 0x02,
  POWER_ON = 0x04,
  OLD_IMAGE = 0x10,
  REFRESH = 0x12,
  NEW_IMAGE = 0x13,
  LUT_VCOM = 0x20,
  LUT_WW = 0x21,
  LUT_KW = 0x22,
  LUT_WK = 0x23,
  LUT_KK = 0x24,
  PLL = 0x30,
  CDI = 0x50,
  GATE_SOURCE_TIMING = 0x60,
  RESOLUTION = 0x61,
  VCOM_DC = 0x82,
  PARTIAL_WINDOW = 0x90,
  PARTIAL_IN = 0x91,
  PARTIAL_OUT = 0x92,
  CCSET = 0xe0,
  TSSET = 0xe5,
  POLL_MS = 20,
  TIMEOUT_MS = 5000,
  FAST_POLL_MS = 2,
  FAST_IDLE_MS = 160,
  FAST_TEST_MS = 10000,
};

struct uc8253_state {
  struct pbl_delayed_work poll;
  struct pbl_mutex lock;
  uint64_t fast_until;
  uint64_t started_at;
  uint64_t fired_at;
  uint64_t last_completed_at;
  uint32_t fast_drives;
  uint32_t fast_prepare_ms, fast_busy_ms;
  uint32_t fast_first_ms, fast_last_ms;
  uint32_t full_drives;
  uint32_t last_drive_ms;
  uint32_t last_prepare_ms;
  uint32_t last_busy_ms;
  uint8_t fast_clock;
  uint8_t fast_pulses;
  bool fast_swap;
  uint8_t fast_budget;
  bool fast_window;
  bool fast_keep_trim;
  bool factory_shortened;
  bool factory_keep_black;
  bool freeink_profile;
  uint8_t freeink_black_frames;
  bool freeink_single_plane;
  bool freeink_reset_each;
  bool freeink_ram_seeded;
  uint8_t freeink_next_plane;
  uint16_t freeink_last_left, freeink_last_right, freeink_last_top, freeink_last_bottom;
  bool factory_reverse_planes;
  uint8_t factory_tail;
  uint8_t factory_nonoverlap;
  uint8_t factory_vcom;
  uint16_t factory_clean_every;
  bool needs_clean;
  bool in_flight;
  bool fast_powered;
  bool fast;
  bool saw_busy;
  const struct pbl_display *disp;
  bool valid;
  bool partial;
  bool rotated;
  unsigned elapsed_ms;
};

struct uc8253 {
  struct pbl_display disp;
  struct pbl_spi_dev spi;
  struct pbl_gpio dc, busy, sd_select, radio_select;
  struct uc8253_state *state;
  uint8_t *shown, *next, *packed;
  uint8_t *pending[3];
};

static const struct uc8253 *s_panel;

static const struct uc8253 *prv_panel(const struct pbl_display *disp) {
  return PBL_CONTAINER_OF(disp, const struct uc8253, disp);
}

static int prv_send(const struct uc8253 *panel, uint8_t cmd, const uint8_t *data, size_t len) {
  int ret = pbl_gpio_set(&panel->dc, false);
  if (!ret)
    ret = pbl_spi_write(&panel->spi, &cmd, 1);
  if (!ret && len)
    ret = pbl_gpio_set(&panel->dc, true);
  if (!ret && len)
    ret = pbl_spi_write(&panel->spi, data, len);
  return ret;
}

static int prv_wait(const struct uc8253 *panel) {
  return PBL_POLL_SLEEP_MS(pbl_gpio_get(&panel->busy) == 0, 5U, 2000U);
}

static int prv_start_fast(const struct uc8253 *panel) {
  // UC8253 register LUTs use seven bytes per group, unlike the SSD1681.
  // Drive only transitions. The same-bit entries and VCOM use the neutral level.
  const struct uc8253_state *state = panel->state;
  const uint8_t frames = state->fast_pulses;
  uint8_t vcom[56] = {1, frames, 0, 0, 0, 1};
  uint8_t black_hold[42] = {1, frames, 0, 0, 0, 1};
  uint8_t hold[42] = {1, frames, 0, 0, 0, 1};
  uint8_t lighten[56] = {1, frames | (state->fast_swap ? 0x80 : 0x40), 0, 0, 0, 1};
  uint8_t darken[42] = {1, frames | (state->fast_swap ? 0x40 : 0x80), 0, 0, 0, 1};

  if (state->factory_shortened) {
    // TR7 uses neutral VCOM, a 20-frame transition, and a 10-frame tail.
    // Its black path drives during the tail as well. Keep those level selections.
    vcom[2] = state->factory_tail;
    lighten[2] = state->factory_tail;
    darken[2] = 0x40 | state->factory_tail;
  }
  if (state->freeink_profile) {
    // FreeInk's Murphy DU waveform apportions more time to white, with a
    // neutral tail and a brief black reinforcement. Keep the T-Deck voltages.
    const uint8_t tail = state->factory_tail;
    hold[2] = tail;
    black_hold[2] = tail ? (0x40 | tail) : 0;
    darken[1] = 0x40 | state->freeink_black_frames;
    darken[2] = tail;
  }
  int ret = 0;
  if (!state->fast_keep_trim) {
    ret = prv_send(panel, PSR, (uint8_t[]){0x1e, 0x0d}, 2);
    if (!ret) {
      pbl_sleep_ms(10);
      ret = prv_wait(panel);
    }
  }
  if (!ret)
    ret = prv_send(panel, PSR, (uint8_t[]){0x3f, 0x0d}, 2);
  if (!ret)
    ret = prv_send(panel, RESOLUTION, (uint8_t[]){240, 1, 64}, 3);
  if (!ret && state->factory_shortened)
    ret = prv_send(panel, POWER_SETTING, (uint8_t[]){0x03, 0x10, 0x3f, 0x3f, 0x00}, 5);
  if (!ret && state->factory_shortened)
    ret = prv_send(panel, VCOM_DC, &state->factory_vcom, 1);
  if (!ret && state->factory_shortened)
    ret = prv_send(panel, GATE_SOURCE_TIMING, &state->factory_nonoverlap, 1);
  if (!ret)
    ret = prv_send(panel, PLL, &state->fast_clock, 1);
  if (!ret)
    ret = prv_send(panel, CCSET, (uint8_t[]){0}, 1);
  if (!ret)
    ret = prv_send(panel, CDI, (uint8_t[]){0xd7}, 1);
  if (!ret)
    ret = prv_send(panel, LUT_VCOM, vcom, sizeof(vcom));
  if (!ret)
    ret = prv_send(panel, LUT_WW, state->factory_shortened && !state->freeink_profile ? vcom : hold,
                   sizeof(hold));
  if (!ret && !state->freeink_single_plane)
    ret = prv_send(panel, LUT_KW, lighten, state->freeink_profile ? sizeof(lighten) : sizeof(hold));
  if (!ret && !state->freeink_single_plane)
    ret = prv_send(panel, LUT_WK, darken, sizeof(darken));
  if (!ret)
    ret = prv_send(panel, LUT_KK,
                   state->freeink_profile     ? black_hold
                   : state->factory_shortened ? (state->factory_keep_black ? darken : vcom)
                                              : hold,
                   sizeof(hold));
  if (!ret)
    ret = prv_send(panel, POWER_ON, nullptr, 0);
  if (!ret)
    ret = prv_wait(panel);
  panel->state->freeink_ram_seeded = false;
  panel->state->freeink_next_plane = 1;
  panel->state->fast_powered = ret == 0;
  return ret;
}

// Three bitplanes store up to seven follow-up pulses per pixel.
static uint8_t prv_pending_mask(const struct uc8253 *panel, size_t pos) {
  return panel->pending[0][pos] | panel->pending[1][pos] | panel->pending[2][pos];
}

static void prv_commit_pulses(const struct uc8253 *panel, size_t size) {
  const unsigned budget = panel->state->fast_budget - 1U;
  const uint32_t reload[] = {
    -(uint32_t)(budget & 1U), -(uint32_t)((budget >> 1) & 1U), -(uint32_t)((budget >> 2) & 1U)
  };
  for (size_t i = 0; i < size; i += sizeof(uint32_t)) {
    uint32_t shown, next, pending[3];
    memcpy(&shown, panel->shown + i, sizeof(shown));
    memcpy(&next, panel->next + i, sizeof(next));
    for (unsigned plane = 0; plane < 3; ++plane) {
      memcpy(&pending[plane], panel->pending[plane] + i, sizeof(pending[plane]));
    }
    const uint32_t changed = shown ^ next;
    uint32_t borrow = pending[0] | pending[1] | pending[2];
    for (unsigned plane = 0; plane < 3; ++plane) {
      const uint32_t old = pending[plane];
      const uint32_t updated = ((old ^ borrow) & ~changed) | (reload[plane] & changed);
      borrow &= ~old;
      memcpy(panel->pending[plane] + i, &updated, sizeof(updated));
    }
  }
}

static void prv_poll(struct pbl_work *work) {
  struct uc8253_state *state = PBL_CONTAINER_OF(work, struct uc8253_state, poll.work);
  const struct uc8253 *panel = prv_panel(state->disp);
  pbl_mutex_lock(&state->lock, PBL_FOREVER);
  if (!state->in_flight) {
    if (state->fast_powered) {
      (void)prv_send(panel, POWER_OFF, nullptr, 0);
      state->fast_powered = false;
    }
    pbl_mutex_unlock(&state->lock);
    return;
  }

  int ret = pbl_gpio_get(&panel->busy);
  const unsigned interval = state->fast ? FAST_POLL_MS : POLL_MS;
  state->saw_busy |= ret > 0;
  if ((ret > 0 && state->elapsed_ms < TIMEOUT_MS) ||
      (!ret && state->fast && !state->saw_busy && state->elapsed_ms < 12U)) {
    state->elapsed_ms += interval;
    (void)pbl_delayed_work_reschedule(&pbl_sys_workq_high, &state->poll, PBL_MSEC(interval));
    pbl_mutex_unlock(&state->lock);
    return;
  }
  if (ret > 0 || (!ret && state->fast && !state->saw_busy)) {
    if (state->fast) {
      PBL_LOG_WRN("Fast refresh BUSY timeout: level=%d seen=%u after=%u ms", ret,
                  (unsigned)state->saw_busy, (unsigned)(pbl_uptime_ms() - state->fired_at));
      state->fast_until = 0;
    }
    ret = -ETIMEDOUT;
  }
  if (!ret && state->partial)
    ret = prv_send(panel, PARTIAL_OUT, nullptr, 0);
  if (!state->fast || ret || pbl_uptime_ms() >= state->fast_until ||
      (state->freeink_profile && state->freeink_reset_each)) {
    const int off = prv_send(panel, POWER_OFF, nullptr, 0);
    if (!ret)
      ret = off;
    state->fast_powered = false;
  } else {
    (void)pbl_delayed_work_reschedule(&pbl_sys_workq, &state->poll, PBL_MSEC(FAST_IDLE_MS));
  }
  state->in_flight = false;
  state->valid = ret == 0;
  if (!ret) {
    uint64_t now = pbl_uptime_ms();
    state->last_drive_ms = now - state->started_at;
    state->last_prepare_ms = state->fired_at - state->started_at;
    state->last_busy_ms = now - state->fired_at;
    state->last_completed_at = now;
    if (state->fast) {
      if (state->fast_drives++ == 0) {
        state->fast_first_ms = now;
      } else {
        state->fast_prepare_ms += state->last_prepare_ms;
        state->fast_busy_ms += state->last_busy_ms;
      }
      state->fast_last_ms = now;
      if (state->freeink_single_plane) {
        state->freeink_ram_seeded = true;
        state->freeink_next_plane ^= 1U;
      }
    }
    state->full_drives++;
    const size_t size = state->disp->props.height * (state->disp->props.width / 8U);
    if (state->fast && state->fast_budget > 1) {
      prv_commit_pulses(panel, size);
    } else if (state->needs_clean) {
      for (unsigned plane = 0; plane < 3; ++plane) {
        memset(panel->pending[plane], 0, size);
      }
    }
    state->needs_clean = state->fast;
    memcpy(panel->shown, panel->next, size);
  }
  pbl_mutex_unlock(&state->lock);
  pbl_display_complete(state->disp, ret);
}

static int prv_init(const struct pbl_display *disp) {
  const struct uc8253 *panel = prv_panel(disp);
  panel->state->disp = disp;
  pbl_mutex_init(&panel->state->lock);
  s_panel = panel;
  pbl_delayed_work_init(&panel->state->poll, prv_poll);
  int ret = pbl_gpio_configure(&panel->sd_select, PBL_GPIO_OUTPUT_INACTIVE);
  if (!ret)
    ret = pbl_gpio_configure(&panel->radio_select, PBL_GPIO_OUTPUT_INACTIVE);
  if (!ret)
    ret = pbl_gpio_configure(&panel->dc, PBL_GPIO_OUTPUT_INACTIVE);
  if (!ret)
    ret = pbl_gpio_configure(&panel->busy, PBL_GPIO_INPUT);
  if (!ret)
    ret = pbl_spi_setup(&panel->spi);
  if (ret != 0) {
    PBL_LOG_ERR("Display setup failed (%d)", ret);
  }
  return ret;
}

static int prv_enable(const struct pbl_display *disp) {
  prv_panel(disp)->state->valid = false;
  return 0;
}

static int prv_disable(const struct pbl_display *disp) {
  return 0;
}

static int prv_rotate(const struct pbl_display *disp, bool rotated) {
  prv_panel(disp)->state->rotated = rotated;
  return 0;
}

static int prv_freeink_write_transitions(const struct uc8253 *panel, bool swap) {
  const struct uc8253_state *state = panel->state;
  const uint8_t tail = state->factory_tail;
  const uint8_t white[56] = {1, 0x80 | state->fast_pulses, tail, 0, 0, 1};
  const uint8_t black[56] = {1, 0x40 | state->freeink_black_frames, tail, 0, 0, 1};
  int ret = prv_send(panel, LUT_KW, swap ? black : white, sizeof(white));
  if (!ret)
    ret = prv_send(panel, LUT_WK, swap ? white : black, 42);
  return ret;
}

static int prv_update(const struct pbl_display *disp, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  const struct uc8253 *panel = prv_panel(disp);
  struct uc8253_state *state = panel->state;
  pbl_mutex_lock(&state->lock, PBL_FOREVER);
  state->started_at = pbl_uptime_ms();
  state->fast = state->valid && state->started_at < state->fast_until;
  if (state->fast && state->factory_shortened && state->factory_clean_every && state->needs_clean &&
      state->fast_drives % state->factory_clean_every == 0)
    state->fast = false;
  const bool top_up = state->fast && state->fast_budget > 1;
  const bool clean = !state->fast && state->needs_clean;
  unsigned width = disp->props.width;
  unsigned height = disp->props.height;
  unsigned pitch = width / 8U;
  unsigned left = pitch, right = 0, top = height, bottom = 0;
  for (unsigned y = 0; y < height; ++y) {
    unsigned sy = state->rotated ? height - 1U - y : y;
    for (unsigned col = 0; col < pitch; ++col) {
      const unsigned src_col = state->rotated ? pitch - 1U - col : col;
      uint8_t value = buf->data[sy * buf->pitch + src_col];
      if (!state->rotated) {
        value = (value >> 4) | (value << 4);
        value = ((value & 0xccU) >> 2) | ((value & 0x33U) << 2);
        value = ((value & 0xaaU) >> 1) | ((value & 0x55U) << 1);
      }
      unsigned pos = y * pitch + col;
      panel->next[pos] = value;
      if (value != panel->shown[pos] || (top_up && prv_pending_mask(panel, pos))) {
        if (col < left)
          left = col;
        if (col > right)
          right = col;
        if (y < top)
          top = y;
        bottom = y;
      }
    }
  }
  if (state->valid && top == height && !clean) {
    pbl_mutex_unlock(&state->lock);
    pbl_display_complete(disp, 0);
    return 0;
  }

  state->partial = state->valid && !clean;
  state->valid = false;
  int ret = prv_wait(panel);

  if (state->fast) {
    if (!ret && !state->fast_powered)
      ret = prv_start_fast(panel);
  } else {
    // Newton-re verified software reset on each OTP update.
    if (!ret && state->fast_powered) {
      ret = prv_send(panel, POWER_OFF, nullptr, 0);
      if (!ret)
        ret = prv_wait(panel);
    }
    state->fast_powered = false;
    if (!ret)
      ret = prv_send(panel, PSR, (uint8_t[]){0x1e, 0x0d}, 2);
    if (!ret) {
      pbl_sleep_ms(10);
      ret = prv_wait(panel);
    }
    if (!ret)
      ret = prv_send(panel, PSR, (uint8_t[]){0x1f, 0x0d}, 2);
    if (!ret)
      ret = prv_send(panel, RESOLUTION, (uint8_t[]){width, height >> 8, height}, 3);
    if (!ret)
      ret = prv_send(panel, POWER_ON, nullptr, 0);
    if (!ret)
      ret = prv_wait(panel);
    if (!ret)
      ret = prv_send(panel, CCSET, (uint8_t[]){state->partial ? 2 : 0}, 1);
    if (!ret && state->partial)
      ret = prv_send(panel, TSSET, (uint8_t[]){0x79}, 1);
    if (!ret)
      ret = prv_send(panel, CDI, (uint8_t[]){state->partial ? 0xd7 : 0x97}, 1);
  }
  const bool reuse_plane = state->fast && state->freeink_single_plane;
  unsigned first_plane = 0;
  unsigned final_plane = 2;
  if (!ret && reuse_plane) {
    const unsigned changed_left = left, changed_right = right;
    const unsigned changed_top = top, changed_bottom = bottom;
    if (!state->freeink_ram_seeded) {
      // Both planes start from the same image. Later each scan overwrites the older plane.
      ret = prv_send(panel, OLD_IMAGE, panel->shown, pitch * height);
      if (!ret)
        ret = prv_send(panel, NEW_IMAGE, panel->shown, pitch * height);
    } else {
      // The plane being overwritten can still contain the previous scan's changed region.
      left = PBL_MIN(left, state->freeink_last_left);
      right = PBL_MAX(right, state->freeink_last_right);
      top = PBL_MIN(top, state->freeink_last_top);
      bottom = PBL_MAX(bottom, state->freeink_last_bottom);
    }
    state->freeink_last_left = changed_left;
    state->freeink_last_right = changed_right;
    state->freeink_last_top = changed_top;
    state->freeink_last_bottom = changed_bottom;
    first_plane = state->freeink_next_plane;
    final_plane = first_plane + 1;
    if (!ret)
      ret = prv_freeink_write_transitions(panel, first_plane == 0);
  }
  if (!ret && state->partial) {
    ret = prv_send(panel, PARTIAL_IN, nullptr, 0);
    if (!ret) {
      uint8_t bounds[] = {
        left * 8U,
        right * 8U + 7U,
        top >> 8,
        top,
        bottom >> 8,
        bottom,
        !(state->fast && state->fast_window)
      };
      ret = prv_send(panel, PARTIAL_WINDOW, bounds, sizeof(bounds));
    }
  } else {
    left = top = 0;
    right = pitch - 1U;
    bottom = height - 1U;
  }
  for (unsigned plane = first_plane; !ret && plane < final_plane; ++plane) {
    const uint8_t *image =
        !reuse_plane && plane == 0 && state->partial ? panel->shown : panel->next;
    const bool reverse = state->fast && state->factory_shortened && state->factory_reverse_planes;
    ret = prv_send(panel, (plane == 0) != reverse ? OLD_IMAGE : NEW_IMAGE, nullptr, 0);
    if (!ret)
      ret = pbl_gpio_set(&panel->dc, true);
    const unsigned region_pitch = right - left + 1U;
    const uint8_t *region = image + top * pitch + left;
    const bool masks = state->fast && !(state->factory_shortened && state->factory_keep_black);
    if (!ret && (region_pitch != pitch || masks)) {
      for (unsigned y = top; y <= bottom; ++y) {
        const size_t offset = y * pitch + left;
        uint8_t *dst = panel->packed + (y - top) * region_pitch;
        if (masks) {
          for (unsigned x = 0; x < region_pitch; ++x) {
            const size_t pos = offset + x;
            const uint8_t target = panel->next[pos];
            uint8_t drive = target ^ panel->shown[pos];
            if (top_up) {
              drive |= prv_pending_mask(panel, pos);
            }
            // With DDX=1, 00 holds, 01 drives black and 10 drives white.
            dst[x] = drive & (plane == 0 ? ~target : target);
          }
        } else {
          memcpy(dst, image + offset, region_pitch);
        }
      }
      region = panel->packed;
    }
    if (!ret)
      ret = pbl_spi_write(&panel->spi, region, region_pitch * (bottom - top + 1U));
  }
  state->fired_at = pbl_uptime_ms();
  if (!ret)
    ret = prv_send(panel, REFRESH, nullptr, 0);
  if (!ret) {
    state->needs_clean |= state->fast;
    state->saw_busy = false;
    state->in_flight = true;
    state->elapsed_ms = state->fast ? FAST_POLL_MS : POLL_MS;
    (void)pbl_delayed_work_reschedule(&pbl_sys_workq_high, &state->poll,
                                      PBL_MSEC(state->elapsed_ms));
  }
  if (ret != 0) {
    if (state->fast) {
      (void)prv_send(panel, POWER_OFF, nullptr, 0);
      state->fast_powered = false;
      state->fast_until = 0;
    }
    PBL_LOG_ERR("Display update failed (%d)", ret);
  }
  pbl_mutex_unlock(&state->lock);
  return ret;
}

static const struct pbl_display_ops s_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
  .set_rotated = prv_rotate,
  .update = prv_update,
};

#define PBL_DISPLAY_UC8253_DEFINE(sym, name, bus, cs, hz, dc_pin, busy_pin, sd, radio, w, h)    \
  static_assert((w) == 240 && (h) == 320, "GDEQ031T10 geometry");                               \
  static struct uc8253_state sym##_state;                                                       \
  static uint8_t sym##_shown[(w) / 8 * (h)], sym##_next[(w) / 8 * (h)];                         \
  static uint8_t sym##_packed[(w) / 8 * (h)], sym##_pending[3][(w) / 8 * (h)];                  \
  PBL_DISPLAY_STATE_DEFINE(sym);                                                                \
  PBL_DEVICE_INSTANCE(sym, struct uc8253, struct pbl_display, disp) {                           \
    .disp =                                                                                     \
        PBL_DISPLAY_INIT(sym, name, &(bus)->dev, &s_ops, w, h, PBL_DISPLAY_FORMAT_MONO, false), \
    .spi = PBL_SPI_DEV(bus, cs, hz, 0), .dc = dc_pin, .busy = busy_pin, .sd_select = sd,        \
    .radio_select = radio, .state = &sym##_state, .shown = sym##_shown, .next = sym##_next,     \
    .packed = sym##_packed, .pending = {sym##_pending[0], sym##_pending[1], sym##_pending[2]},  \
  }

#ifdef CONFIG_SHELL
static int prv_cmd_fast(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (!s_panel)
    return -ENODEV;
  unsigned long hz = 180, pulses = 1, swap = 1, budget = 8, window = 0, keep_trim = 0;
  if ((argc > 1 && pbl_shell_strtoul(argv[1], &hz)) ||
      (argc > 2 && pbl_shell_strtoul(argv[2], &pulses)) ||
      (argc > 3 && pbl_shell_strtoul(argv[3], &swap)) ||
      (argc > 4 && pbl_shell_strtoul(argv[4], &budget)) ||
      (argc > 5 && pbl_shell_strtoul(argv[5], &window)) ||
      (argc > 6 && pbl_shell_strtoul(argv[6], &keep_trim)) ||
      (hz != 65 && hz != 100 && hz != 140 && hz != 180 && hz != 200) || pulses < 1 || pulses > 3 ||
      swap > 1 || budget < 1 || budget > 8 || window > 1 || keep_trim > 1)
    return -EINVAL;
  struct uc8253_state *state = s_panel->state;
  pbl_mutex_lock(&state->lock, PBL_FOREVER);
  if (state->fast_powered || (state->in_flight && state->fast)) {
    pbl_mutex_unlock(&state->lock);
    return -EBUSY;
  }
  switch (hz) {
    case 65:
      state->fast_clock = 0x0c;
      break;
    case 100:
      state->fast_clock = 0x13;
      break;
    case 140:
      state->fast_clock = 0x19;
      break;
    case 180:
      state->fast_clock = 0x1d;
      break;
    default:
      state->fast_clock = 0x1f;
      break;
  }
  state->fast_pulses = pulses;
  state->fast_swap = swap;
  state->fast_budget = budget;
  state->fast_window = window;
  state->fast_keep_trim = keep_trim;
  state->factory_shortened = false;
  state->freeink_profile = false;
  state->freeink_single_plane = false;
  state->fast_until = pbl_uptime_ms() + FAST_TEST_MS;
  state->fast_drives = 0;
  state->fast_first_ms = state->fast_last_ms = 0;
  state->fast_prepare_ms = state->fast_busy_ms = 0;
  pbl_mutex_unlock(&state->lock);
  pbl_shell_print(sh, "Volatile scan enabled for %u ms", FAST_TEST_MS);
  return 0;
}

static int prv_cmd_factory(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (!s_panel)
    return -ENODEV;
  static const unsigned clocks[32] = {
    5,  10, 15, 20,  25,  30,  35,  40,  45,  50,  55,  60,  65,  70,  75,  80,
    85, 90, 95, 100, 105, 110, 115, 120, 130, 140, 150, 160, 170, 180, 190, 200,
  };
  unsigned long hz, drive, tail, reinforce, window, reverse = 0, nonoverlap = 2;
  if (pbl_shell_strtoul(argv[1], &hz) || pbl_shell_strtoul(argv[2], &drive) ||
      pbl_shell_strtoul(argv[3], &tail) || pbl_shell_strtoul(argv[4], &reinforce) ||
      pbl_shell_strtoul(argv[5], &window) || (argc > 6 && pbl_shell_strtoul(argv[6], &reverse)) ||
      (argc > 7 && pbl_shell_strtoul(argv[7], &nonoverlap)) || nonoverlap > 2 || reverse > 1 ||
      drive < 1 || drive > 20 || tail > 10 || reinforce > 1 || window > 1)
    return -EINVAL;
  unsigned clock = 0;
  while (clock < PBL_ARRAY_SIZE(clocks) && clocks[clock] != hz)
    ++clock;
  if (clock == PBL_ARRAY_SIZE(clocks))
    return -EINVAL;
  struct uc8253_state *state = s_panel->state;
  pbl_mutex_lock(&state->lock, PBL_FOREVER);
  if (state->fast_powered || (state->in_flight && state->fast)) {
    pbl_mutex_unlock(&state->lock);
    return -EBUSY;
  }
  state->fast_clock = clock;
  state->fast_pulses = drive;
  state->fast_swap = true;
  state->fast_budget = reinforce ? 1 : 8;
  state->fast_window = window;
  state->fast_keep_trim = false;
  state->factory_shortened = true;
  state->freeink_profile = false;
  state->freeink_single_plane = false;
  state->factory_keep_black = reinforce;
  state->factory_reverse_planes = reverse;
  state->factory_nonoverlap = nonoverlap * 0x11;
  state->factory_tail = tail;
  state->fast_until = pbl_uptime_ms() + FAST_TEST_MS;
  state->fast_drives = 0;
  state->fast_first_ms = state->fast_last_ms = 0;
  state->fast_prepare_ms = state->fast_busy_ms = 0;
  pbl_mutex_unlock(&state->lock);
  pbl_shell_print(sh, "Volatile factory-derived scan enabled for %u ms", FAST_TEST_MS);
  return 0;
}

static int prv_cmd_freeink(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (!s_panel)
    return -ENODEV;
  unsigned long hz, white, black, tail, timing, reverse = 0, single_plane = 0, reset_each = 0;
  if (pbl_shell_strtoul(argv[1], &hz) || pbl_shell_strtoul(argv[2], &white) ||
      pbl_shell_strtoul(argv[3], &black) || pbl_shell_strtoul(argv[4], &tail) ||
      pbl_shell_strtoul(argv[5], &timing) || (argc > 6 && pbl_shell_strtoul(argv[6], &reverse)) ||
      (argc > 7 && pbl_shell_strtoul(argv[7], &single_plane)) ||
      (argc > 8 && pbl_shell_strtoul(argv[8], &reset_each)) || single_plane > 1 || reset_each > 1 ||
      (single_plane && reset_each) ||
      (hz != 50 && hz != 100 && hz != 140 && hz != 180 && hz != 200) || white < 1 || white > 20 ||
      black < 1 || black > white || tail > 1 || timing > 2 || reverse > 1)
    return -EINVAL;

  const uint8_t codes[] = {0x09, 0x13, 0x19, 0x1d, 0x1f};
  const unsigned index = (hz == 50) ? 0 : (hz == 100) ? 1 : (hz == 140) ? 2 : (hz == 180) ? 3 : 4;
  struct uc8253_state *state = s_panel->state;
  pbl_mutex_lock(&state->lock, PBL_FOREVER);
  if (state->fast_powered || (state->in_flight && state->fast)) {
    pbl_mutex_unlock(&state->lock);
    return -EBUSY;
  }
  state->fast_clock = codes[index];
  state->fast_pulses = white;
  state->fast_swap = true;
  state->fast_budget = 1;
  state->fast_window = true;
  state->fast_keep_trim = false;
  state->factory_shortened = true;
  state->freeink_profile = true;
  state->freeink_single_plane = single_plane;
  state->freeink_reset_each = reset_each;
  state->freeink_black_frames = black;
  state->factory_keep_black = true;
  state->factory_reverse_planes = reverse;
  state->factory_nonoverlap = timing * 0x11;
  state->factory_tail = tail;
  state->fast_until = pbl_uptime_ms() + FAST_TEST_MS;
  state->fast_drives = 0;
  state->fast_first_ms = state->fast_last_ms = 0;
  state->fast_prepare_ms = state->fast_busy_ms = 0;
  pbl_mutex_unlock(&state->lock);
  pbl_shell_print(sh, "Volatile FreeInk-style scan enabled for %u ms", FAST_TEST_MS);
  return 0;
}

static int prv_cmd_clean_every(const struct pbl_shell *sh, size_t argc, char **argv) {
  unsigned long scans;
  if (pbl_shell_strtoul(argv[1], &scans) || scans > 300)
    return -EINVAL;
  if (!s_panel)
    return -ENODEV;
  struct uc8253_state *state = s_panel->state;
  pbl_mutex_lock(&state->lock, PBL_FOREVER);
  state->factory_clean_every = scans;
  pbl_mutex_unlock(&state->lock);
  pbl_shell_print(sh, "Factory test uses a full clean every %u fast scans (0 disables it)",
                  (unsigned)scans);
  return 0;
}

static int prv_cmd_vcom(const struct pbl_shell *sh, size_t argc, char **argv) {
  unsigned long trim;
  if (pbl_shell_strtoul(argv[1], &trim) || trim > 0x0f)
    return -EINVAL;
  if (!s_panel)
    return -ENODEV;
  struct uc8253_state *state = s_panel->state;
  pbl_mutex_lock(&state->lock, PBL_FOREVER);
  if (state->fast_powered || (state->in_flight && state->fast)) {
    pbl_mutex_unlock(&state->lock);
    return -EBUSY;
  }
  // TR7 partial uses 0x00. TR4 at room temperature uses 0x0f.
  state->factory_vcom = trim;
  pbl_mutex_unlock(&state->lock);
  pbl_shell_print(sh, "Factory test VCOM trim %u", (unsigned)trim);
  return 0;
}

static int prv_cmd_stat(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (!s_panel)
    return -ENODEV;
  struct uc8253_state *state = s_panel->state;
  pbl_mutex_lock(&state->lock, PBL_FOREVER);
  pbl_shell_print(sh, "refreshes=%u fast=%u last_ms=%u prepare_ms=%u busy_ms=%u completed_at_ms=%u",
                  (unsigned)state->full_drives, (unsigned)state->fast_drives,
                  (unsigned)state->last_drive_ms, (unsigned)state->last_prepare_ms,
                  (unsigned)state->last_busy_ms, (unsigned)state->last_completed_at);
  pbl_shell_print(sh, "fast_span_ms=%u fast_prepare_total_ms=%u fast_busy_total_ms=%u",
                  (unsigned)(state->fast_last_ms - state->fast_first_ms),
                  (unsigned)state->fast_prepare_ms, (unsigned)state->fast_busy_ms);
  pbl_mutex_unlock(&state->lock);
  return 0;
}

#ifdef CONFIG_BOARD_T_DECK_PRO
// The UC8253 drives the same SDA used for writes. Disconnect the host output before reading.
static int prv_read_sda(const struct uc8253 *panel, uint8_t cmd, uint8_t *bytes, size_t len) {
  const struct pbl_spi_bus *bus = panel->spi.bus;
  const struct pbl_spi_esp32c3 *esp = PBL_CONTAINER_OF(bus, struct pbl_spi_esp32c3, bus);
  const struct pbl_gpio *cs = &bus->cs_gpios[panel->spi.cs];
  const struct pbl_gpio sda = PBL_GPIO(panel->busy.port, 33, 0);
  const struct pbl_gpio scl = PBL_GPIO(panel->busy.port, 36, 0);
  pbl_sem_take(&bus->state->lock, PBL_FOREVER);
  pbl_gpio_configure(&scl, PBL_GPIO_OUTPUT_LOW);
  pbl_gpio_configure(&sda, PBL_GPIO_OUTPUT_LOW);
  pbl_gpio_set(&panel->dc, false);
  pbl_gpio_set(cs, true);
  for (unsigned bit = 0; bit < 8; ++bit) {
    pbl_gpio_set(&sda, (cmd & (0x80U >> bit)) != 0);
    pbl_busy_wait_us(1);
    pbl_gpio_set(&scl, true);
    pbl_busy_wait_us(1);
    pbl_gpio_set(&scl, false);
  }
  pbl_gpio_set(cs, false);
  pbl_gpio_configure(&sda, PBL_GPIO_INPUT);
  pbl_gpio_set(&panel->dc, true);
  pbl_busy_wait_us(1);
  pbl_gpio_set(cs, true);
  for (size_t i = 0; i < len; ++i) {
    uint8_t byte = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
      pbl_busy_wait_us(1);
      pbl_gpio_set(&scl, true);
      byte = (byte << 1) | (pbl_gpio_get(&sda) > 0);
      pbl_busy_wait_us(1);
      pbl_gpio_set(&scl, false);
    }
    bytes[i] = byte;
  }
  pbl_gpio_set(cs, false);
  const int ret = pbl_pinctrl_select_state(&esp->pinctrl, PBL_PINCTRL_STATE_DEFAULT);
  pbl_sem_give(&bus->state->lock);
  return ret;
}

static int prv_cmd_otp(const struct pbl_shell *sh, size_t argc, char **argv) {
  static uint8_t image[4097];
  static bool loaded;
  unsigned long offset = 0;
  if (argc > 1 && (pbl_shell_strtoul(argv[1], &offset) || offset > 3840 || offset % 256))
    return -EINVAL;
  if (!s_panel)
    return -ENODEV;
  if (!offset) {
    struct uc8253_state *state = s_panel->state;
    pbl_mutex_lock(&state->lock, PBL_FOREVER);
    if (state->in_flight || state->fast_powered) {
      pbl_mutex_unlock(&state->lock);
      return -EBUSY;
    }
    uint8_t rev[4] = {0};
    int ret = prv_read_sda(s_panel, 0x70, rev, sizeof(rev));
    if (!ret)
      ret = prv_read_sda(s_panel, 0xa2, image, sizeof(image));
    pbl_mutex_unlock(&state->lock);
    if (ret)
      return ret;
    loaded = true;
    pbl_shell_print(sh, "revision=%02x %02x %02x %02x dummy=%02x", rev[0], rev[1], rev[2], rev[3],
                    image[0]);
  }
  if (!loaded)
    return -ENODATA;
  for (unsigned i = offset; i < offset + 256; i += 16) {
    char hex[33];
    static const char digits[] = "0123456789abcdef";
    for (unsigned j = 0; j < 16; ++j) {
      const uint8_t byte = image[i + j + 1];
      hex[2 * j] = digits[byte >> 4];
      hex[2 * j + 1] = digits[byte & 15];
    }
    hex[32] = 0;
    pbl_shell_print(sh, "%04x:%s", i, hex);
  }
  return 0;
}
#endif

PBL_SHELL_SUBCMD_SET_CREATE(sub_uc8253);
PBL_SHELL_CMD_REGISTER(uc8253, sub_uc8253, "UC8253 display test", nullptr);
PBL_SHELL_SUBCMD_ADD(sub_uc8253, fast, nullptr,
                     "10-second test [Hz] [1-3 frames] [swap 0|1] [1-8 pulses] [window 0|1] "
                     "[keep trim 0|1]",
                     prv_cmd_fast, 1, 6);
PBL_SHELL_SUBCMD_ADD(sub_uc8253, factory, nullptr,
                     "Test TR7 Hz drive tail reinforce window [reverse] [timing 0-2]",
                     prv_cmd_factory, 6, 2);
PBL_SHELL_SUBCMD_ADD(sub_uc8253, clean, nullptr,
                     "Full clean every N factory test scans, 0 to disable", prv_cmd_clean_every, 2,
                     0);
PBL_SHELL_SUBCMD_ADD(sub_uc8253, vcom, nullptr, "Factory test VCOM trim 0-15", prv_cmd_vcom, 2, 0);
PBL_SHELL_SUBCMD_ADD(
    sub_uc8253, freeink, nullptr,
    "Test asymmetric waveform Hz white black tail timing [reverse] [one plane] [reset]",
    prv_cmd_freeink, 6, 3);
PBL_SHELL_SUBCMD_ADD(sub_uc8253, stat, nullptr, "Show completed panel refreshes", prv_cmd_stat, 1,
                     0);
#ifdef CONFIG_BOARD_T_DECK_PRO
PBL_SHELL_SUBCMD_ADD(sub_uc8253, otp, nullptr, "Read factory OTP [offset]", prv_cmd_otp, 1, 1);
#endif
#endif

#include PBL_DT_INSTANCES(ultrachip_uc8253)
