/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <string.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/display.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/spi.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/util/misc.h>

#ifdef CONFIG_DISPLAY_UC8253_PIXELDRIVE
#include "pixeldrive.h"
#include "pixeldrive_panel.h"

#include <pbl/kernel/mutex.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/time.h>
#endif

PBL_LOG_MODULE_DEFINE(uc8253, LOG_LEVEL_DEBUG);

enum {
  PSR = 0x00,
  POWER_OFF = 0x02,
  POWER_ON = 0x04,
  OLD_IMAGE = 0x10,
  REFRESH = 0x12,
  NEW_IMAGE = 0x13,
  CDI = 0x50,
  RESOLUTION = 0x61,
  PARTIAL_WINDOW = 0x90,
  PARTIAL_IN = 0x91,
  PARTIAL_OUT = 0x92,
  CCSET = 0xe0,
  TSSET = 0xe5,
  POLL_MS = 20,
  TIMEOUT_MS = 5000,
};

struct uc8253_state {
  struct pbl_delayed_work poll;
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
  uint8_t *shown, *next;
};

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

#ifdef CONFIG_DISPLAY_UC8253_PIXELDRIVE
// Watchface animation with PixelDrive: each pixel a frame changes is driven for a few short
// scans of its own while the others are held, instead of one waveform per frame. The planner
// keeps the target image in the driver's `shown` buffer, in the controller's byte order.
// One panel: the state is not per instance.

#define PD_PITCH  30U
#define PD_HEIGHT 320U
// Scans a changed pixel is driven for, and on top of what a pixel that turns back has to undo
#define PD_BUDGET     5U
#define PD_TURN_EXTRA 2U
// Without frames for this long the controller is powered off
#define PD_IDLE_MS 400U
// Rows sent in one write
#define PD_BATCH_ROWS 32U

static struct {
  // The panel, the planner and the image buffers
  struct pbl_mutex lock;
  struct pbl_sem wake;
  struct pbl_thread thread;
  struct fi_pd tb;
  struct fi_pd_panel seq;
  struct fi_pd_port port;
  bool ready;
  bool enabled;
  // The controller's two planes trade places when a refresh ends, until the next reset
  bool swap;
  bool traded;
  // Frames shown since a stock waveform last drew the image
  bool used;
  uint32_t used_ms;
  // Seconds of frames before a full stock refresh clears what the scans left, 0 for never
  uint32_t clean_s;
  uint32_t cleans;
  uint32_t frames;
  uint32_t scans;
  uint32_t scan_ms;
  uint32_t wait_ms;
  uint32_t write_ms;
  uint32_t failures;
} s_pd;

static uint8_t s_pd_flight[FI_PD_FLIGHT_BYTES(PD_PITCH, PD_HEIGHT, 1U)];
static uint8_t s_pd_left[FI_PD_TILE_BYTES(PD_PITCH, PD_HEIGHT, 1U, 8U)];
static uint8_t s_pd_dirty[FI_PD_DIRTY_BYTES(PD_PITCH, PD_HEIGHT, 1U, 8U)];
static uint8_t s_pd_count[FI_PD_COUNT_BYTES(PD_PITCH, PD_HEIGHT)];
static uint8_t s_pd_rows[PD_PITCH * PD_BATCH_ROWS];
PBL_THREAD_STACK_DEFINE(s_pd_stack, 2048);

static void prv_pd_lock(void) {
  (void)pbl_mutex_lock(&s_pd.lock, PBL_FOREVER);
}

static void prv_pd_unlock(void) {
  pbl_mutex_unlock(&s_pd.lock);
}

static int prv_pd_command(void *ctx, uint8_t cmd, const uint8_t *data, size_t len) {
  return prv_send(ctx, cmd, data, len);
}

static int prv_pd_window(void *ctx, const struct fi_pd_window *w) {
  const uint8_t bounds[] = {w->x0 * 8U, w->x1 * 8U + 7U, w->y0 >> 8, w->y0, w->y1 >> 8, w->y1, 1};
  int ret = prv_send(ctx, PARTIAL_IN, nullptr, 0);
  if (!ret)
    ret = prv_send(ctx, PARTIAL_WINDOW, bounds, sizeof(bounds));
  return ret;
}

// The rows of a planner window, after the command that takes them
static int prv_pd_rows(const struct uc8253 *panel, enum fi_pd_plane plane,
                       const struct fi_pd_window *w) {
  // The register that holds the plane now
  const bool old = (plane == FI_PD_PLANE_OLD) != s_pd.traded;
  int ret = prv_send(panel, old ? OLD_IMAGE : NEW_IMAGE, nullptr, 0);
  if (!ret)
    ret = pbl_gpio_set(&panel->dc, true);
  const unsigned bytes = w->x1 - w->x0 + 1U;
  unsigned held = 0;
  for (unsigned y = w->y0; !ret && y <= w->y1; ++y) {
    const struct fi_pd_window line = {.x0 = w->x0, .x1 = w->x1, .y0 = y, .y1 = y};
    fi_pd_read(&s_pd.tb, plane, nullptr, 0, &line, &s_pd_rows[held * bytes], bytes);
    if (++held == PD_BATCH_ROWS || y == w->y1) {
      ret = pbl_spi_write(&panel->spi, s_pd_rows, held * bytes);
      held = 0;
    }
  }
  return ret;
}

static int prv_pd_write_plane(void *ctx, enum fi_pd_plane plane, const struct fi_pd_window *w) {
  const uint32_t start = (uint32_t)pbl_uptime_ms();
  int ret = prv_pd_window(ctx, w);
  if (!ret)
    ret = prv_pd_rows(ctx, plane, w);
  if (!ret)
    ret = prv_send(ctx, PARTIAL_OUT, nullptr, 0);
  s_pd.write_ms += (uint32_t)pbl_uptime_ms() - start;
  return ret;
}

static int prv_pd_wait(void *ctx, bool refresh) {
  const struct uc8253 *panel = ctx;
  const uint32_t start = (uint32_t)pbl_uptime_ms();
  if (refresh) {
    // BUSY takes a moment to answer the refresh command
    (void)PBL_POLL_SLEEP_MS(pbl_gpio_get(&panel->busy) > 0, 1U, 20U);
  }
  int ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&panel->busy) == 0, 1U, 2000U);
  if (refresh) {
    s_pd.wait_ms += (uint32_t)pbl_uptime_ms() - start;
    if (!ret && s_pd.swap) {
      s_pd.traded = !s_pd.traded;
    }
  }
  return ret;
}

// Reset the controller as the stock path does before a refresh, power it for scans and give it
// both planes whole: nothing says what its RAM holds after the reset
static int prv_pd_enter(const struct uc8253 *panel) {
  unsigned width = panel->disp.props.width;
  unsigned height = panel->disp.props.height;
  const struct fi_pd_window all = {.x0 = 0, .x1 = PD_PITCH - 1U, .y0 = 0, .y1 = PD_HEIGHT - 1U};
  int ret = prv_wait(panel);
  if (!ret)
    ret = prv_send(panel, PSR, (uint8_t[]){0x1e, 0x0d}, 2);
  if (!ret) {
    pbl_sleep_ms(10);
    ret = prv_wait(panel);
  }
  if (!ret)
    ret = prv_send(panel, PSR, s_pd.seq.cfg.u.uc.psr, 2);
  if (!ret)
    ret = prv_send(panel, RESOLUTION, (uint8_t[]){width, height >> 8, height}, 3);
  s_pd.traded = false;
  s_pd.seq.powered = false;
  if (!ret)
    ret = fi_pd_panel_enter(&s_pd.seq, &s_pd.port);
  if (!ret)
    ret = prv_pd_rows(panel, FI_PD_PLANE_OLD, &all);
  if (!ret)
    ret = prv_pd_rows(panel, FI_PD_PLANE_NEW, &all);
  if (ret != 0) {
    s_pd.seq.entered = false;
  }
  return ret;
}

// The controller and the planner no longer agree: the next stock refresh is a full one
static void prv_pd_fail(const struct uc8253 *panel) {
  s_pd.failures++;
  fi_pd_invalidate(&s_pd.tb);
  s_pd.seq.entered = false;
  panel->state->valid = false;
  (void)prv_send(panel, POWER_OFF, nullptr, 0);
}

// Upload what changed and scan once. Holding the lock.
static int prv_pd_step(const struct uc8253 *panel) {
  const uint32_t start = (uint32_t)pbl_uptime_ms();
  bool scanned = false;
  int ret = s_pd.seq.entered ? 0 : prv_pd_enter(panel);
  if (!ret)
    ret = fi_pd_panel_step(&s_pd.seq, &s_pd.tb, &s_pd.port, &scanned);
  if (ret != 0) {
    PBL_LOG_ERR("PixelDrive scan failed (%d)", ret);
    prv_pd_fail(panel);
  } else if (scanned) {
    s_pd.scans++;
    s_pd.scan_ms += (uint32_t)pbl_uptime_ms() - start;
  }
  return ret;
}

// Bring both planes to the image and stop scanning. Holding the lock.
static void prv_pd_leave(const struct uc8253 *panel, bool power_off) {
  if (!s_pd.seq.entered) {
    return;
  }
  int ret = fi_pd_panel_leave(&s_pd.seq, &s_pd.tb, &s_pd.port);
  if (!ret && power_off) {
    ret = prv_send(panel, POWER_OFF, nullptr, 0);
    if (!ret)
      ret = prv_wait(panel);
  }
  if (ret != 0) {
    prv_pd_fail(panel);
  }
}

// Let the pixels in flight land and hand the panel to the stock path. Holding the lock.
static void prv_pd_finish(const struct uc8253 *panel) {
  if (!s_pd.ready) {
    return;
  }
  for (unsigned i = 0; i < 1000U && fi_pd_valid(&s_pd.tb) && !fi_pd_idle(&s_pd.tb); i++) {
    if (prv_pd_step(panel) != 0) {
      break;
    }
  }
  prv_pd_leave(panel, false);
  fi_pd_invalidate(&s_pd.tb);
  if (s_pd.used) {
    // A full stock refresh clears what the short scans left
    s_pd.used = false;
    panel->state->valid = false;
  }
}

// Take a watchface frame, already in `next`. Holding the lock.
static bool prv_pd_take(const struct uc8253 *panel, const struct pbl_display_buffer *buf) {
  if (!s_pd.ready || !s_pd.enabled || !buf->continuous || !panel->state->valid ||
      !fi_pd_valid(&s_pd.tb)) {
    return false;
  }
  const uint32_t now = (uint32_t)pbl_uptime_ms();
  if (!s_pd.used) {
    s_pd.used_ms = now;
  } else if (s_pd.clean_s != 0 && now - s_pd.used_ms >= s_pd.clean_s * 1000U) {
    // The stock path draws this frame with a full refresh
    s_pd.cleans++;
    return false;
  }
  (void)fi_pd_submit(&s_pd.tb, panel->next, PD_PITCH, 0, PD_HEIGHT - 1U);
  s_pd.frames++;
  s_pd.used = true;
  pbl_sem_give(&s_pd.wake);
  return true;
}

static void prv_pd_thread(void *arg) {
  const struct uc8253 *panel = arg;
  for (;;) {
    prv_pd_lock();
    bool busy = fi_pd_valid(&s_pd.tb) && !fi_pd_idle(&s_pd.tb);
    bool entered = s_pd.seq.entered;
    prv_pd_unlock();
    int woken = pbl_sem_take(&s_pd.wake,
                             busy ? PBL_NO_WAIT : (entered ? PBL_MSEC(PD_IDLE_MS) : PBL_FOREVER));
    prv_pd_lock();
    if (fi_pd_valid(&s_pd.tb) && !fi_pd_idle(&s_pd.tb)) {
      (void)prv_pd_step(panel);
    } else if (woken != 0 && s_pd.seq.entered) {
      prv_pd_leave(panel, true);
    }
    prv_pd_unlock();
    // Whatever waits for the lock gets it between scans
    pbl_sleep_ms(1);
  }
}

static void prv_pd_init(const struct uc8253 *panel) {
  static const struct fi_pd_config config = {
    .width_bytes = PD_PITCH,
    .height = PD_HEIGHT,
    .flight_scale = 1U,
    .tile_bytes = 1U,
    .tile_rows = 8U,
    .budget = PD_BUDGET,
    .turn_extra = PD_TURN_EXTRA,
  };
  const struct fi_pd_buffers buffers = {
    .flight = s_pd_flight,
    .left = s_pd_left,
    .dirty = s_pd_dirty,
    .shown = panel->shown,
    .count = s_pd_count,
  };
  pbl_mutex_init(&s_pd.lock);
  pbl_sem_init(&s_pd.wake, 0, 1);
  s_pd.port = (struct fi_pd_port){
    .ctx = (void *)panel,
    .command = prv_pd_command,
    .write_plane = prv_pd_write_plane,
    .scan_window = prv_pd_window,
    .wait = prv_pd_wait,
  };
  fi_pd_panel_uc8253_gdeq031t10(&s_pd.seq.cfg);
  // As measured on another UC8253 panel; "epd pixeldrive planes fixed" if this one keeps them
  s_pd.swap = true;
  if (!fi_pd_init(&s_pd.tb, &config, &buffers)) {
    return;
  }
  const struct pbl_thread_attr attr = {
    .name = "PixelDrive",
    .entry = prv_pd_thread,
    .arg = (void *)panel,
    .prio = CONFIG_KERNEL_MAIN_THREAD_PRIO,
    .privileged = true,
    .stack = s_pd_stack,
    .stack_size = sizeof(s_pd_stack),
  };
  s_pd.ready = pbl_thread_create(&s_pd.thread, &attr) == 0;
  s_pd.enabled = s_pd.ready;
}

static bool prv_animates(const struct pbl_display *disp) {
  return s_pd.ready && s_pd.enabled;
}
#else
static void prv_pd_lock(void) {
}
static void prv_pd_unlock(void) {
}
#endif

static void prv_poll(struct pbl_work *work) {
  struct uc8253_state *state = PBL_CONTAINER_OF(work, struct uc8253_state, poll.work);
  const struct uc8253 *panel = prv_panel(state->disp);
  int ret = pbl_gpio_get(&panel->busy);
  if (ret > 0 && state->elapsed_ms < TIMEOUT_MS) {
    state->elapsed_ms += POLL_MS;
    (void)pbl_delayed_work_schedule(&pbl_sys_workq, &state->poll, PBL_MSEC(POLL_MS));
    return;
  }
  if (ret > 0)
    ret = -ETIMEDOUT;
  if (!ret && state->partial)
    ret = prv_send(panel, PARTIAL_OUT, nullptr, 0);
  if (!ret)
    ret = prv_send(panel, POWER_OFF, nullptr, 0);
  PBL_LOG_DBG("Refresh completed in %u ms (%d)", state->elapsed_ms, ret);
  prv_pd_lock();
  state->valid = ret == 0;
  if (!ret) {
    memcpy(panel->shown, panel->next, state->disp->props.height * (state->disp->props.width / 8U));
#ifdef CONFIG_DISPLAY_UC8253_PIXELDRIVE
    // Both planes hold the image shown
    if (s_pd.ready) {
      fi_pd_reset(&s_pd.tb, panel->next, PD_PITCH);
    }
#endif
  }
  prv_pd_unlock();
  pbl_display_complete(state->disp, ret);
}

static int prv_init(const struct pbl_display *disp) {
  const struct uc8253 *panel = prv_panel(disp);
  panel->state->disp = disp;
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
#ifdef CONFIG_DISPLAY_UC8253_PIXELDRIVE
  if (!ret) {
    prv_pd_init(panel);
  }
#endif
  return ret;
}

// Stop any scans; the next update is a full refresh
static void prv_forget(const struct pbl_display *disp) {
  prv_pd_lock();
#ifdef CONFIG_DISPLAY_UC8253_PIXELDRIVE
  if (s_pd.ready) {
    prv_pd_leave(prv_panel(disp), true);
    fi_pd_invalidate(&s_pd.tb);
    s_pd.used = false;
  }
#endif
  prv_panel(disp)->state->valid = false;
  prv_pd_unlock();
}

static int prv_enable(const struct pbl_display *disp) {
  prv_forget(disp);
  return 0;
}

static int prv_disable(const struct pbl_display *disp) {
  prv_forget(disp);
  return 0;
}

static int prv_rotate(const struct pbl_display *disp, bool rotated) {
  prv_panel(disp)->state->rotated = rotated;
  return 0;
}

static int prv_update(const struct pbl_display *disp, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  const struct uc8253 *panel = prv_panel(disp);
  struct uc8253_state *state = panel->state;
  unsigned width = disp->props.width;
  unsigned height = disp->props.height;
  unsigned pitch = width / 8U;
  unsigned left = pitch, right = 0, top = height, bottom = 0;
  prv_pd_lock();
  for (unsigned y = 0; y < height; ++y) {
    unsigned sy = state->rotated ? height - 1U - y : y;
    for (unsigned col = 0; col < pitch; ++col) {
      uint8_t value = 0;
      for (unsigned bit = 0; bit < 8; ++bit) {
        unsigned x = col * 8U + bit;
        unsigned sx = state->rotated ? width - 1U - x : x;
        value |= ((buf->data[sy * buf->pitch + sx / 8U] >> (sx % 8U)) & 1U) << (7U - bit);
      }
      unsigned pos = y * pitch + col;
      panel->next[pos] = value;
      if (value != panel->shown[pos]) {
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
  if (state->valid && top == height) {
    prv_pd_unlock();
    pbl_display_complete(disp, 0);
    return 0;
  }
#ifdef CONFIG_DISPLAY_UC8253_PIXELDRIVE
  if (prv_pd_take(panel, buf)) {
    prv_pd_unlock();
    pbl_display_complete(disp, 0);
    return 0;
  }
  prv_pd_finish(panel);
#endif

  // Newton-re verified software reset on each update and OTP differential mode.
  state->partial = state->valid;
  state->valid = false;
  int ret = prv_wait(panel);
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
  if (!ret && state->partial) {
    ret = prv_send(panel, PARTIAL_IN, nullptr, 0);
    if (!ret) {
      uint8_t bounds[] = {left * 8U, right * 8U + 7U, top >> 8, top, bottom >> 8, bottom, 1};
      ret = prv_send(panel, PARTIAL_WINDOW, bounds, sizeof(bounds));
    }
  } else {
    left = top = 0;
    right = pitch - 1U;
    bottom = height - 1U;
  }
  for (unsigned plane = 0; !ret && plane < 2; ++plane) {
    const uint8_t *image = plane == 0 && state->partial ? panel->shown : panel->next;
    ret = prv_send(panel, plane == 0 ? OLD_IMAGE : NEW_IMAGE, nullptr, 0);
    if (!ret)
      ret = pbl_gpio_set(&panel->dc, true);
    for (unsigned y = top; !ret && y <= bottom; ++y) {
      ret = pbl_spi_write(&panel->spi, image + y * pitch + left, right - left + 1U);
    }
  }
  if (!ret)
    ret = prv_send(panel, REFRESH, nullptr, 0);
  if (!ret) {
    state->elapsed_ms = POLL_MS;
    (void)pbl_delayed_work_schedule(&pbl_sys_workq, &state->poll, PBL_MSEC(POLL_MS));
  }
  prv_pd_unlock();
  if (ret != 0) {
    PBL_LOG_ERR("Display update failed (%d)", ret);
  }
  return ret;
}

static const struct pbl_display_ops s_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
  .set_rotated = prv_rotate,
  .update = prv_update,
#ifdef CONFIG_DISPLAY_UC8253_PIXELDRIVE
  .animates = prv_animates,
#endif
};

#if defined(CONFIG_DISPLAY_UC8253_PIXELDRIVE) && defined(CONFIG_SHELL)
#include <pbl/shell/shell.h>

static int prv_cmd_pixeldrive(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (!s_pd.ready) {
    return -ENOTSUP;
  }
  unsigned long v[2] = {0, 0};
  bool planes = argc == 3 && strcmp(argv[1], "planes") == 0;
  for (size_t i = 2; !planes && i < argc && i < 4; i++) {
    if (pbl_shell_strtoul(argv[i], &v[i - 2]) != 0) {
      return -EINVAL;
    }
  }

  // Settings change between scans
  prv_pd_lock();
  int ret = 0;
  if (argc == 2 && strcmp(argv[1], "on") == 0) {
    s_pd.enabled = true;
  } else if (argc == 2 && strcmp(argv[1], "off") == 0) {
    s_pd.enabled = false;
  } else if (argc == 2 && strcmp(argv[1], "reset") == 0) {
    s_pd.frames = s_pd.scans = s_pd.scan_ms = s_pd.wait_ms = s_pd.write_ms = s_pd.failures = 0;
    s_pd.tb.stats = (struct fi_pd_stats){0};
  } else if (argc == 3 && strcmp(argv[1], "budget") == 0 && v[0] >= 1 && v[0] <= 15) {
    fi_pd_set_budget(&s_pd.tb, (uint8_t)v[0]);
  } else if (argc == 4 && strcmp(argv[1], "frames") == 0 && v[0] >= 1 && v[0] <= 63 && v[1] >= 1 &&
             v[1] <= 63) {
    s_pd.seq.cfg.frames_black = (uint8_t)v[0];
    s_pd.seq.cfg.frames_white = (uint8_t)v[1];
  } else if (argc == 3 && strcmp(argv[1], "extra") == 0 && v[0] <= 15) {
    s_pd.tb.cfg.turn_extra = (uint8_t)v[0];
  } else if (argc == 3 && strcmp(argv[1], "clock") == 0 && v[0] <= 0x1f) {
    s_pd.seq.cfg.u.uc.pll_scan = (uint8_t)v[0];
  } else if (argc == 3 && strcmp(argv[1], "vcom") == 0 && v[0] <= 0x7f) {
    s_pd.seq.cfg.u.uc.vdcs = (uint8_t)v[0];
  } else if (argc == 3 && strcmp(argv[1], "clean") == 0 && v[0] <= 86400) {
    s_pd.clean_s = v[0];
  } else if (planes && strcmp(argv[2], "swap") == 0) {
    s_pd.swap = true;
  } else if (planes && strcmp(argv[2], "fixed") == 0) {
    s_pd.swap = false;
  } else if (argc != 1) {
    ret = -EINVAL;
  }
  const struct fi_pd_stats stats = s_pd.tb.stats;
  const struct fi_pd_panel_config cfg = s_pd.seq.cfg;
  unsigned budget = s_pd.tb.cfg.budget;
  unsigned extra = s_pd.tb.cfg.turn_extra;
  bool valid = fi_pd_valid(&s_pd.tb);
  prv_pd_unlock();
  if (ret != 0) {
    pbl_shell_error(sh,
                    "pixeldrive [on|off|reset|budget <scans>|frames <black> <white>|"
                    "extra <scans>|clock <pll>|vcom <code>|clean <seconds>|planes fixed|swap]");
    return ret;
  }

  pbl_shell_print(sh, "PixelDrive %s%s: %u scans a pixel, %u more for one that turns back",
                  s_pd.enabled ? "on" : "off", valid ? "" : " (waiting for a stock refresh)",
                  budget, extra);
  pbl_shell_print(sh,
                  "%u black and %u white frames a scan, clock 0x%02x, VCOM code 0x%02x, planes %s",
                  cfg.frames_black, cfg.frames_white, cfg.u.uc.pll_scan, cfg.u.uc.vdcs,
                  s_pd.swap ? "trade places after a scan" : "fixed");
  pbl_shell_print(sh, "%u frames, %u scans, %u ms each with their uploads, %u failures",
                  (unsigned)s_pd.frames, (unsigned)s_pd.scans,
                  s_pd.scans ? (unsigned)(s_pd.scan_ms / s_pd.scans) : 0U, (unsigned)s_pd.failures);
  pbl_shell_print(sh, "of that %u ms the waveform and %u ms sending planes",
                  s_pd.scans ? (unsigned)(s_pd.wait_ms / s_pd.scans) : 0U,
                  s_pd.scans ? (unsigned)(s_pd.write_ms / s_pd.scans) : 0U);
  pbl_shell_print(sh, "%u plane bytes in %u windows, %u old plane rewrites",
                  (unsigned)stats.upload_bytes, (unsigned)stats.uploads, (unsigned)stats.restarts);
  pbl_shell_print(sh, "cleaning refresh every %u s (0 is never), %u so far", (unsigned)s_pd.clean_s,
                  (unsigned)s_pd.cleans);
  return 0;
}

static const struct pbl_shell_cmd sub_epd[] = {
  PBL_SHELL_CMD_ARG(
      pixeldrive, nullptr,
      "PixelDrive [on|off|reset|budget N|frames B W|extra N|clock N|vcom N|clean S|planes MODE]",
      prv_cmd_pixeldrive, 1, 3),
  PBL_SHELL_SUBCMD_SET_END,
};

PBL_SHELL_CMD_REGISTER(epd, sub_epd, "E-paper controller", nullptr);
#endif

#define PBL_DISPLAY_UC8253_DEFINE(sym, name, bus, cs, hz, dc_pin, busy_pin, sd, radio, w, h)    \
  static_assert((w) == 240 && (h) == 320, "GDEQ031T10 geometry");                               \
  static struct uc8253_state sym##_state;                                                       \
  static uint8_t sym##_shown[(w) / 8 * (h)], sym##_next[(w) / 8 * (h)];                         \
  PBL_DISPLAY_STATE_DEFINE(sym);                                                                \
  PBL_DEVICE_INSTANCE(sym, struct uc8253, struct pbl_display, disp) {                           \
    .disp =                                                                                     \
        PBL_DISPLAY_INIT(sym, name, &(bus)->dev, &s_ops, w, h, PBL_DISPLAY_FORMAT_MONO, false), \
    .spi = PBL_SPI_DEV(bus, cs, hz, 0), .dc = dc_pin, .busy = busy_pin, .sd_select = sd,        \
    .radio_select = radio, .state = &sym##_state, .shown = sym##_shown, .next = sym##_next,     \
  }

#include PBL_DT_INSTANCES(ultrachip_uc8253)
