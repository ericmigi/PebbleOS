/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "uc8279_x4_pixeldrive.h"

#include <errno.h>
#include <string.h>

#include <pbl/kernel/delay.h>
#include <pbl/kernel/mutex.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>

#if defined(CONFIG_SOC_ESP32S3_PSRAM) || defined(CONFIG_DISPLAY_UC8279_SIM)
#include <pbl/system/psram.h>
#define HAVE_PSRAM 1
#endif

#include "pixeldrive.h"
#include "pixeldrive_panel.h"

// The framebuffer the UC8279 probe accepts: a bit per panel pixel
#define FB_WIDTH  480U
#define FB_HEIGHT 800U
#define FB_PITCH  (FB_WIDTH / 8U)
// Pixels in flight are kept per 2x2 panel pixels, as watchfaces draw them, and counted per
// 16x16: rows of 16 keep a window's controller bytes whole on the quarter-turned panel
#define FLIGHT_SCALE 2U
#define TILE_BYTES   2U
#define TILE_ROWS    16U
// Tiles with pixels in flight at a time, a sixth of the panel; beyond that a tile is driven
// whole, which keeps the image right with kernel RAM for these only
#define FLIGHT_SLOTS 254U
// A window is staged in the transfer tile, as rows of a framebuffer
#define WINDOW_ROWS (UC8279_TRANSFER_BYTES / FB_PITCH / TILE_ROWS * TILE_ROWS)
// Tiles of the stock path's checksums and repair marks
#define STOCK_TILE 32U

// Scans a changed pixel is driven for, and frames of each scan
#define DEFAULT_BUDGET 6U
#define DEFAULT_FRAMES 2U
// Plane bytes uploaded before a scan goes ahead with what it has
#define DEFAULT_UPLOAD_LIMIT 4096U
// Without frames for this long the stock waveform settles what PixelDrive touched
#define SETTLE_MS 425U
// Frames closer than this are one burst, for the rate shown
#define BURST_GAP_MS 500U

static struct {
  // The planner, and the framebuffer while the planner's view of it is read or changed
  struct pbl_mutex lock;
  struct fi_pd tb;
  struct fi_pd_panel seq;
  struct fi_pd_port port;
  const uint8_t *frame;
  bool ready;
  bool enabled;
  // SSD1677: frames were shown since the stock path last refreshed, which it has no record of
  bool ssd_shown;
  // A bit for every pixel, in external RAM, rather than the pool of 2x2 tiles
  bool exact;
  // Frames shown since the stock waveform last settled the image
  bool touched;
  bool settle_request;
  // The even row of a pair, waiting for the odd one
  bool pair_pending;
  uint16_t pair_y;
  uint16_t pair_x0;
  uint16_t pair_x1;
  uint8_t pair[FB_PITCH];
  uint32_t frames;
  // Why frames were left to the stock waveforms
  uint32_t not_diffed;
  uint32_t not_continuous;
  uint32_t not_synced;
  // Frames that changed the framebuffer without a report while pixels were in flight
  uint32_t overrun;
  uint32_t scans;
  // Submitted frame generations observed in NEW uploads and in completed scans.
  uint32_t uploaded_frame;
  uint32_t scanned_frame;
  uint32_t fresh_scans;
  uint32_t scan_ms;
  // Of that, waiting for the waveform and sending planes
  uint32_t wait_ms;
  uint32_t write_ms;
  uint32_t failures;
  uint32_t last_frame_ms;
  uint32_t burst_frames;
  uint32_t burst_ms;
} s_pixeldrive;

static uint8_t s_flight[FI_PD_POOL_BYTES(FLIGHT_SLOTS, TILE_BYTES, TILE_ROWS, FLIGHT_SCALE)];
static uint8_t s_map[FI_PD_MAP_BYTES(FB_PITCH, FB_HEIGHT, TILE_BYTES, TILE_ROWS)];
static uint8_t s_left[FI_PD_TILE_BYTES(FB_PITCH, FB_HEIGHT, TILE_BYTES, TILE_ROWS)];
static uint8_t s_dirty[FI_PD_DIRTY_BYTES(FB_PITCH, FB_HEIGHT, TILE_BYTES, TILE_ROWS)];

static void prv_lock(void) {
  (void)pbl_mutex_lock(&s_pixeldrive.lock, PBL_FOREVER);
}

static void prv_unlock(void) {
  pbl_mutex_unlock(&s_pixeldrive.lock);
}

static struct pbl_display_ssd1677_window prv_scan_window(const struct pbl_display_ssd1677 *epd,
                                                         const struct fi_pd_window *w) {
  return uc8279_x4_scan_rect(epd, w->x0 * 8U, w->y0, w->x1 * 8U + 7U, w->y1);
}

// The module's SSD1677 rather than one of its UltraChip controllers
static bool prv_ssd(const struct pbl_display_ssd1677 *epd) {
  return !epd->state->uc8279;
}

// The panel shows these rows now: the stock path's view of them follows
static void prv_note_shown(const struct pbl_display_ssd1677 *epd, const struct fi_pd_window *w) {
  struct pbl_display_ssd1677_state *state = epd->state;
  if (prv_ssd(epd)) {
    // The SSD1677 path is brought back with a clearing refresh instead
    return;
  }
  for (unsigned ty = w->y0 / STOCK_TILE; ty <= w->y1 / STOCK_TILE; ty++) {
    for (unsigned tx = w->x0 * 8U / STOCK_TILE; tx <= (w->x1 * 8U + 7U) / STOCK_TILE; tx++) {
      const uint8_t *data =
          s_pixeldrive.frame + ty * STOCK_TILE * FB_PITCH + tx * (STOCK_TILE / 8U);
      state->tile_crc[ty][tx] = uc8279_x4_tile_crc(data, FB_PITCH, STOCK_TILE / 8U, STOCK_TILE);
      state->repair_tiles[ty] |= (uint16_t)(1U << tx);
    }
  }
}

// Experiment: a register written before every scan, zero-padded to its length
static struct {
  uint8_t cmd;
  uint8_t len;
  uint8_t data[60];
} s_extra;

static int prv_port_command(void *ctx, uint8_t cmd, const uint8_t *data, size_t len) {
  if (cmd == 0x12 && s_extra.len != 0U) {
    int ret = epaper_write_command(ctx, s_extra.cmd, s_extra.data, s_extra.len);
    if (ret != 0) {
      return ret;
    }
  }
  return epaper_write_command(ctx, cmd, data, len);
}

static int prv_port_scan_window(void *ctx, const struct fi_pd_window *w) {
  if (prv_ssd(ctx)) {
    // An SSD1677 scans its whole glass
    return 0;
  }
  const struct pbl_display_ssd1677_window scan = prv_scan_window(ctx, w);
  return uc8279_x4_partial_window(ctx, &scan);
}

static int prv_port_write_plane(void *ctx, enum fi_pd_plane plane, const struct fi_pd_window *w) {
  const struct pbl_display_ssd1677 *epd = ctx;
  uint8_t *tile = uc8279_x4_transfer_tile();
  const uint32_t start = (uint32_t)pbl_uptime_ms();

  // A copy of the rows, so the compositor may draw the next frame during the transfer
  prv_lock();
  fi_pd_read(&s_pixeldrive.tb, plane, s_pixeldrive.frame, FB_PITCH, w, tile + w->x0, FB_PITCH);
  if (plane == FI_PD_PLANE_NEW) {
    s_pixeldrive.uploaded_frame = s_pixeldrive.frames;
    prv_note_shown(epd, w);
  }
  prv_unlock();

  // The rotation reads a whole framebuffer: one whose rows from y0 on are the tile's
  const uint8_t *frame = (const uint8_t *)((uintptr_t)tile - (uintptr_t)w->y0 * FB_PITCH);
  const struct pbl_display_ssd1677_window scan = prv_scan_window(epd, w);
  int ret;
  if (prv_ssd(epd)) {
    // NEW is the black and white RAM, OLD the red
    ret = epaper_ssd_write_ram(epd, plane == FI_PD_PLANE_OLD ? 0x26 : 0x24, frame, &scan);
  } else {
    ret = uc8279_x4_partial_window(epd, &scan);
    if (ret == 0) {
      ret = epaper_write_window(epd, plane == FI_PD_PLANE_OLD ? 0x10 : 0x13, frame, &scan, false);
    }
    if (ret == 0) {
      ret = epaper_write_command(epd, 0x92, nullptr, 0);
    }
  }
  s_pixeldrive.write_ms += (uint32_t)pbl_uptime_ms() - start;
  return ret;
}

static int prv_port_wait(void *ctx, bool refresh) {
  const struct pbl_display_ssd1677 *epd = ctx;
  const uint32_t start = (uint32_t)pbl_uptime_ms();
  if (prv_ssd(epd)) {
    // BUSY is high for as long as the controller works
    pbl_busy_wait_us(200);
    int ret = epaper_ssd_wait(epd);
    if (refresh) {
      s_pixeldrive.wait_ms += (uint32_t)pbl_uptime_ms() - start;
    }
    return ret;
  }
  if (refresh) {
    int ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 0, 1, 100);
    if (ret != 0) {
      return ret;
    }
  }
  int ret = uc8279_x4_wait(epd);
  if (refresh) {
    s_pixeldrive.wait_ms += (uint32_t)pbl_uptime_ms() - start;
  }
  return ret;
}

static void prv_port_lock(void *ctx) {
  prv_lock();
}

static void prv_port_unlock(void *ctx) {
  prv_unlock();
}

void uc8279_pixeldrive_init(const struct pbl_display_ssd1677 *epd) {
  static const struct fi_pd_config config = {
    .width_bytes = FB_PITCH,
    .height = FB_HEIGHT,
    .flight_scale = FLIGHT_SCALE,
    .tile_bytes = TILE_BYTES,
    .tile_rows = TILE_ROWS,
    .budget = DEFAULT_BUDGET,
    .window_rows = WINDOW_ROWS,
    .flight_slots = FLIGHT_SLOTS,
  };
  const struct fi_pd_buffers buffers = {
    .flight = s_flight,
    .left = s_left,
    .dirty = s_dirty,
    .map = s_map,
  };
  const struct fi_pd_config *use = &config;
  const struct fi_pd_buffers *mem = &buffers;
#ifdef HAVE_PSRAM
  // With external RAM every pixel has a bit and a scan counter of its own
  static const struct fi_pd_config exact = {
    .width_bytes = FB_PITCH,
    .height = FB_HEIGHT,
    .flight_scale = 1U,
    .tile_bytes = 1U,
    .tile_rows = 8U,
    .budget = DEFAULT_BUDGET,
    .window_rows = WINDOW_ROWS,
    // Two scans on top of what a turn has to undo. A full budget for every turn looks
    // cleaner in motion and left an image in a panel after an afternoon of it.
    .turn_extra = 2U,
  };
  static struct fi_pd_buffers exact_mem;
  // Taken once: the memory is not given back
  if (exact_mem.flight == nullptr) {
    exact_mem = (struct fi_pd_buffers){
      .flight = pbl_psram_alloc(FI_PD_FLIGHT_BYTES(FB_PITCH, FB_HEIGHT, 1U)),
      .left = pbl_psram_alloc(FI_PD_TILE_BYTES(FB_PITCH, FB_HEIGHT, 1U, 8U)),
      .dirty = pbl_psram_alloc(FI_PD_DIRTY_BYTES(FB_PITCH, FB_HEIGHT, 1U, 8U)),
      .count = pbl_psram_alloc(FI_PD_COUNT_BYTES(FB_PITCH, FB_HEIGHT)),
    };
  }
  if (exact_mem.flight != nullptr && exact_mem.left != nullptr && exact_mem.dirty != nullptr) {
    use = &exact;
    mem = &exact_mem;
    s_pixeldrive.exact = true;
  }
#endif

  pbl_mutex_init(&s_pixeldrive.lock);
  s_pixeldrive.port = (struct fi_pd_port){
    .ctx = (void *)epd,
    .command = prv_port_command,
    .write_plane = prv_port_write_plane,
    .scan_window = prv_port_scan_window,
    .wait = prv_port_wait,
    .lock = prv_port_lock,
    .unlock = prv_port_unlock,
  };
  // The values for this controller; another controller is another configuration
  if (prv_ssd(epd)) {
    fi_pd_panel_ssd1677_x4(&s_pixeldrive.seq.cfg);
  } else if (epd->state->uc8179) {
    fi_pd_panel_uc8179_x4(&s_pixeldrive.seq.cfg);
    // This driver's scan direction, under which both controllers take the same rows
    s_pixeldrive.seq.cfg.u.uc.psr[0] = 0x37;
  } else {
    fi_pd_panel_uc8279_x4(&s_pixeldrive.seq.cfg);
  }
  // The UC8179 reads its planes only as a refresh starts, and every refresh costs it five
  // frames before the waveform. Ink answers a few long pulses far better than many short ones:
  // four scans of 16 frames each way, found clean and black on an X4 Pro.
  s_pixeldrive.seq.cfg.frames_black = epd->state->uc8179 ? 16U : DEFAULT_FRAMES;
  s_pixeldrive.seq.cfg.frames_white = epd->state->uc8179 ? 16U : DEFAULT_FRAMES;
  if (prv_ssd(epd)) {
    // The SSD1677 starts a scan at once, so short scans cost it nothing in drive. Two frames
    // a scan rather than one: the ink answers a 40 ms pulse better than two of 20
    s_pixeldrive.seq.cfg.frames_black = 2U;
    s_pixeldrive.seq.cfg.frames_white = 2U;
  }
  s_pixeldrive.seq.cfg.upload_limit =
      (use != &config && mem->count != nullptr) ? 0U : DEFAULT_UPLOAD_LIMIT;
  // A framebuffer of the panel's size, shown pixel for pixel
  s_pixeldrive.ready = epd->disp.props.width == FB_WIDTH && epd->disp.props.height == FB_HEIGHT &&
                       epd->scale == 1U && epd->quarter && fi_pd_init(&s_pixeldrive.tb, use, mem);
  s_pixeldrive.enabled = s_pixeldrive.ready;
  if (s_pixeldrive.ready && epd->state->uc8179) {
    fi_pd_set_budget(&s_pixeldrive.tb, 4U);
    s_pixeldrive.tb.cfg.turn_extra = 2U;
  }
  if (s_pixeldrive.ready && prv_ssd(epd)) {
    // Eight of them a pixel, and four more for one that turns back, which is what clears
    // the trail behind a moving shape: found clean on an X4 Pro
    fi_pd_set_budget(&s_pixeldrive.tb, 8U);
    s_pixeldrive.tb.cfg.turn_extra = 4U;
  }
}

bool uc8279_pixeldrive_enabled(void) {
  return s_pixeldrive.ready && s_pixeldrive.enabled;
}

static void prv_flush_pair(void) {
  if (!s_pixeldrive.pair_pending) {
    return;
  }
  const size_t len = s_pixeldrive.pair_x1 - s_pixeldrive.pair_x0 + 1U;
  fi_pd_note(&s_pixeldrive.tb, s_pixeldrive.pair_y, s_pixeldrive.pair_x0,
             &s_pixeldrive.pair[s_pixeldrive.pair_x0], nullptr, len);
  memset(&s_pixeldrive.pair[s_pixeldrive.pair_x0], 0, len);
  s_pixeldrive.pair_pending = false;
}

bool uc8279_pixeldrive_diff_begin(const struct pbl_display_ssd1677 *epd) {
  if (!s_pixeldrive.ready) {
    return false;
  }
  // Held until the end of the report: the panel thread reads the rows and the planner together
  prv_lock();
  if (!s_pixeldrive.enabled || !fi_pd_valid(&s_pixeldrive.tb)) {
    prv_unlock();
    return false;
  }
  return true;
}

void uc8279_pixeldrive_diff_row(const struct pbl_display_ssd1677 *epd, uint16_t y, uint16_t x,
                                const uint8_t *changed, size_t len) {
  if (y >= FB_HEIGHT || x >= FB_PITCH || len == 0U) {
    return;
  }
  len = PBL_MIN(len, (size_t)(FB_PITCH - x));
  if (s_pixeldrive.exact) {
    fi_pd_note(&s_pixeldrive.tb, y, x, changed, nullptr, len);
    return;
  }
  const uint16_t x1 = (uint16_t)(x + len - 1U);

  // The planner takes the two rows of a 2x2 pixel together
  if ((y & 1U) == 0U) {
    prv_flush_pair();
    memcpy(&s_pixeldrive.pair[x], changed, len);
    s_pixeldrive.pair_y = y;
    s_pixeldrive.pair_x0 = x;
    s_pixeldrive.pair_x1 = x1;
    s_pixeldrive.pair_pending = true;
    return;
  }
  if (!s_pixeldrive.pair_pending || s_pixeldrive.pair_y + 1U != y) {
    prv_flush_pair();
    fi_pd_note(&s_pixeldrive.tb, (uint16_t)(y - 1U), x, nullptr, changed, len);
    return;
  }
  uint8_t next[FB_PITCH] = {0};
  memcpy(&next[x], changed, len);
  const uint16_t lo = PBL_MIN(s_pixeldrive.pair_x0, x);
  const uint16_t hi = PBL_MAX(s_pixeldrive.pair_x1, x1);
  fi_pd_note(&s_pixeldrive.tb, s_pixeldrive.pair_y, lo, &s_pixeldrive.pair[lo], &next[lo],
             hi - lo + 1U);
  memset(&s_pixeldrive.pair[s_pixeldrive.pair_x0], 0,
         s_pixeldrive.pair_x1 - s_pixeldrive.pair_x0 + 1U);
  s_pixeldrive.pair_pending = false;
}

void uc8279_pixeldrive_diff_end(const struct pbl_display_ssd1677 *epd) {
  prv_flush_pair();
  prv_unlock();
}

bool uc8279_pixeldrive_submit(const struct pbl_display_ssd1677 *epd,
                              const struct pbl_display_buffer *buf) {
  if (!s_pixeldrive.ready || !s_pixeldrive.enabled || buf->pitch != FB_PITCH || buf->settle) {
    return false;
  }
  if (!buf->continuous || buf->detail != nullptr) {
    s_pixeldrive.not_continuous++;
    return false;
  }
  if (!buf->diffed) {
    s_pixeldrive.not_diffed++;
    return false;
  }
  prv_lock();
  bool taken = fi_pd_valid(&s_pixeldrive.tb) && buf->data == s_pixeldrive.frame;
  s_pixeldrive.not_synced += !taken;
  if (taken) {
    uint32_t now = (uint32_t)pbl_uptime_ms();
    uint32_t gap = now - s_pixeldrive.last_frame_ms;
    if (s_pixeldrive.frames != 0U && gap < BURST_GAP_MS) {
      s_pixeldrive.burst_frames++;
      s_pixeldrive.burst_ms += gap;
    }
    s_pixeldrive.last_frame_ms = now;
    s_pixeldrive.frames++;
    s_pixeldrive.touched = true;
  }
  prv_unlock();
  if (taken) {
    s_pixeldrive.ssd_shown = true;
    pbl_sem_give(&epd->state->frame_ready);
  }
  return taken;
}

bool uc8279_pixeldrive_settle(const struct pbl_display_ssd1677 *epd, bool arm, uint32_t *delay) {
  if (!s_pixeldrive.ready) {
    return false;
  }
  prv_lock();
  bool mine =
      s_pixeldrive.touched || (fi_pd_valid(&s_pixeldrive.tb) && !fi_pd_idle(&s_pixeldrive.tb));
  if (mine) {
    *delay = epd->state->repair_disabled ? 0U : SETTLE_MS;
    if (arm && s_pixeldrive.touched) {
      s_pixeldrive.touched = false;
      s_pixeldrive.settle_request = *delay != 0U;
    }
  }
  prv_unlock();
  return mine;
}

bool uc8279_pixeldrive_busy(const struct pbl_display_ssd1677 *epd) {
  if (!s_pixeldrive.ready) {
    return false;
  }
  prv_lock();
  bool busy =
      fi_pd_valid(&s_pixeldrive.tb) && (!fi_pd_idle(&s_pixeldrive.tb) || s_pixeldrive.seq.entered);
  prv_unlock();
  return busy;
}

// Another refresh shows the next frame: forget the planes
static void prv_abandon(const struct pbl_display_ssd1677 *epd) {
  prv_lock();
  fi_pd_invalidate(&s_pixeldrive.tb);
  prv_unlock();
  s_pixeldrive.seq.entered = false;
}

int uc8279_pixeldrive_step(const struct pbl_display_ssd1677 *epd) {
  struct pbl_display_ssd1677_state *state = epd->state;
  if (state->need_half || state->last_was_grey) {
    prv_abandon(epd);
    return 0;
  }

  uint32_t start = (uint32_t)pbl_uptime_ms();
  bool scanned = false;
  int ret = 0;
  if (!s_pixeldrive.seq.entered) {
    s_pixeldrive.seq.powered = state->powered;
    ret = fi_pd_panel_enter(&s_pixeldrive.seq, &s_pixeldrive.port);
    state->powered = s_pixeldrive.seq.powered;
    if (state->powered) {
      state->power_off_pending = false;
    }
  }
  if (ret == 0) {
    ret = fi_pd_panel_step(&s_pixeldrive.seq, &s_pixeldrive.tb, &s_pixeldrive.port, &scanned);
  }
  uint32_t now = (uint32_t)pbl_uptime_ms();
  if (scanned || ret != 0) {
    state->pixeldrive_scrub_pending = true;
  }
  if (ret == 0 && scanned) {
    const struct pbl_display_ssd1677_window scan =
        prv_scan_window(epd, &s_pixeldrive.seq.last_scan);
    if (s_pixeldrive.uploaded_frame != s_pixeldrive.scanned_frame) {
      s_pixeldrive.scanned_frame = s_pixeldrive.uploaded_frame;
      s_pixeldrive.fresh_scans++;
    }
    s_pixeldrive.scans++;
    s_pixeldrive.scan_ms += now - start;
    state->completed_drives++;
    state->last_drive = UC8279_DRIVE_PIXEL;
    state->last_refresh_ms = (uint16_t)(now - start);
    state->last_window_width = (scan.x1 - scan.x0 + 1U) * 8U;
    state->last_window_height = scan.y1 - scan.y0 + 1U;
  }
  if (ret == 0) {
    prv_lock();
    bool idle = fi_pd_idle(&s_pixeldrive.tb);
    prv_unlock();
    if (idle) {
      ret = fi_pd_panel_leave(&s_pixeldrive.seq, &s_pixeldrive.tb, &s_pixeldrive.port);
    }
  }
  if (ret != 0) {
    s_pixeldrive.failures++;
    prv_abandon(epd);
    state->need_half = true;
  }
  state->idle_since_ms = now;
  if (!prv_ssd(epd) && state->powered && epd->power_off_ms != 0U) {
    (void)pbl_delayed_work_reschedule(&pbl_sys_workq, &state->idle, PBL_MSEC(epd->power_off_ms));
  }
  return ret;
}

int uc8279_pixeldrive_finish(const struct pbl_display_ssd1677 *epd, bool frame_intact) {
  struct pbl_display_ssd1677_state *state = epd->state;
  int ret = 0;
  if (!frame_intact && uc8279_pixeldrive_busy(epd)) {
    // The pixels in flight land from a framebuffer that has since changed without a report:
    // nothing says what the panel shows any more
    s_pixeldrive.overrun++;
    prv_abandon(epd);
    state->need_half = true;
    return -EIO;
  }
  for (unsigned i = 0; i < 1000U && ret == 0 && uc8279_pixeldrive_busy(epd); i++) {
    ret = uc8279_pixeldrive_step(epd);
  }
  prv_lock();
  bool settle = s_pixeldrive.settle_request;
  s_pixeldrive.settle_request = false;
  prv_unlock();
  if (prv_ssd(epd)) {
    // The stock path's record of the planes and of the glass is from before these frames:
    // it starts over with a clearing refresh
    if (s_pixeldrive.ssd_shown) {
      prv_abandon(epd);
      state->need_half = true;
    }
    return ret;
  }
  if (settle && ret == 0 && !state->repair_disabled) {
    // An update without changes drives the tiles PixelDrive touched with the stock waveform
    state->repair_armed = true;
    state->repair_pulses = 2;
    state->unsettled_pulses = PBL_MAX(state->unsettled_pulses, 1U);
  }
  return ret;
}

void uc8279_pixeldrive_synced(const struct pbl_display_ssd1677 *epd,
                              const struct pbl_display_buffer *buf, bool ok) {
  struct pbl_display_ssd1677_state *state = epd->state;
  ok = ok && s_pixeldrive.ready && buf->pitch == FB_PITCH && !state->need_half &&
       !state->last_was_grey;
#ifdef CONFIG_DISPLAY_UC8279_LOCAL_TEXT
  ok = ok && !state->cursor_pending;
#endif
  prv_lock();
  if (ok && !state->pixeldrive_scrub_pending) {
    s_pixeldrive.touched = false;
    s_pixeldrive.settle_request = false;
  }
  s_pixeldrive.frame = buf->data;
  if (ok) {
    s_pixeldrive.ssd_shown = false;
    fi_pd_reset(&s_pixeldrive.tb, nullptr, 0);
  } else {
    fi_pd_invalidate(&s_pixeldrive.tb);
  }
  prv_unlock();
}

const uint8_t *uc8279_pixeldrive_frame(void) {
  return s_pixeldrive.frame;
}

#ifdef CONFIG_SHELL
#include <pbl/shell/shell.h>

// Experiment: does the controller take plane writes while a refresh runs? One long refresh of
// every table, and during it three black blocks written to NEW one after another. They show,
// and in turn, only if the writes are taken and the refresh reads the planes as it goes.
static int prv_live_test(const struct pbl_display_ssd1677 *epd, bool before, uint32_t *busy_ms) {
  struct pbl_display_ssd1677_state *state = epd->state;
  static const uint8_t cdi[] = {0x21, 0x07};
  static const uint8_t psr[] = {0x37, 0x0a};
  // Three blocks of 96 by 96, apart along the panel's long side
  static const uint8_t windows[3][9] = {
    {0x00, 0xa0, 0x00, 0xff, 0x01, 0x68, 0x01, 0xc7, 0x01},
    {0x01, 0x60, 0x01, 0xbf, 0x01, 0x68, 0x01, 0xc7, 0x01},
    {0x02, 0x20, 0x02, 0x7f, 0x01, 0x68, 0x01, 0xc7, 0x01},
  };
  static uint8_t block[12U * 96U];
  int ret = 0;
  if (!state->powered) {
    ret = epaper_write_command(epd, 0x04, nullptr, 0);
    if (ret == 0) {
      ret = uc8279_x4_wait(epd);
    }
    state->powered = ret == 0;
  }
  if (ret == 0) {
    ret = epaper_write_command(epd, 0x50, cdi, sizeof(cdi));
  }
  if (ret == 0) {
    ret = epaper_write_command(epd, 0x00, psr, sizeof(psr));
  }
  const uint8_t vdcs = s_pixeldrive.seq.cfg.u.uc.vdcs;
  const uint8_t fast = 0x0f;
  const uint8_t slow = 0x06;
  if (ret == 0) {
    ret = epaper_write_command(epd, 0x82, &vdcs, 1);
  }
  if (ret == 0) {
    ret = epaper_write_command(epd, 0x30, &fast, 1);
  }
  struct fi_pd_panel_config cfg = s_pixeldrive.seq.cfg;
  cfg.frames_black = cfg.frames_white = 63;
  for (unsigned i = 0; i < 5U && ret == 0; i++) {
    uint8_t lut[FI_PD_UC_LUT_BYTES + FI_PD_UC_LUT_PAD_MAX] = {0};
    fi_pd_panel_uc_lut(&cfg, i, lut);
    // Ten times over: about three and a half seconds
    lut[5] = 10;
    ret = epaper_write_command(epd, (uint8_t)(0x20U + i), lut,
                               FI_PD_UC_LUT_BYTES + (i == 1U ? 0U : FI_PD_UC_LUT_PAD_MAX));
  }
  // The control: the same blocks written before the refresh starts, which must show
  for (unsigned i = 0; before && i < 3U && ret == 0; i++) {
    ret = epaper_write_command(epd, 0x91, nullptr, 0);
    if (ret == 0) {
      ret = epaper_write_command(epd, 0x90, windows[i], sizeof(windows[i]));
    }
    if (ret == 0) {
      ret = epaper_write_command(epd, 0x13, block, sizeof(block));
    }
    if (ret == 0) {
      ret = epaper_write_command(epd, 0x92, nullptr, 0);
    }
  }
  const uint32_t start = (uint32_t)pbl_uptime_ms();
  if (ret == 0) {
    ret = epaper_write_command(epd, 0x12, nullptr, 0);
  }
  // One block at half a second, the next two 700 ms apart
  for (unsigned i = 0; !before && i < 3U && ret == 0; i++) {
    pbl_sleep_ms(i == 0U ? 500 : 700);
    ret = epaper_write_command(epd, 0x91, nullptr, 0);
    if (ret == 0) {
      ret = epaper_write_command(epd, 0x90, windows[i], sizeof(windows[i]));
    }
    if (ret == 0) {
      ret = epaper_write_command(epd, 0x13, block, sizeof(block));
    }
  }
  if (ret == 0) {
    ret = uc8279_x4_wait(epd);
  }
  *busy_ms = (uint32_t)pbl_uptime_ms() - start;
  (void)epaper_write_command(epd, 0x92, nullptr, 0);
  (void)epaper_write_command(epd, 0x30, &slow, 1);
  // The planes are no longer what the planner or the stock path think they are
  fi_pd_invalidate(&s_pixeldrive.tb);
  s_pixeldrive.seq.entered = false;
  state->need_half = true;
  return ret;
}

static int prv_cmd_pixeldrive(const struct pbl_shell *sh, size_t argc, char **argv) {
  const struct pbl_display_ssd1677 *epd = s_pixeldrive.port.ctx;
  if (!s_pixeldrive.ready || epd == nullptr) {
    return -ENOTSUP;
  }
  struct pbl_display_ssd1677_state *state = epd->state;
  unsigned long v[8] = {0};
  for (size_t i = 2; i < argc && i < 10; i++) {
    if (pbl_shell_strtoul(argv[i], &v[i - 2]) != 0) {
      return -EINVAL;
    }
  }

  // The panel thread scans under the display lock: settings change between scans
  (void)pbl_mutex_lock(&state->lock, PBL_FOREVER);
  prv_lock();
  int ret = 0;
  if (argc == 2 && strcmp(argv[1], "on") == 0) {
    s_pixeldrive.enabled = true;
  } else if (argc == 2 && strcmp(argv[1], "off") == 0) {
    s_pixeldrive.enabled = false;
  } else if (argc == 2 && strcmp(argv[1], "reset") == 0) {
    s_pixeldrive.frames = s_pixeldrive.scans = s_pixeldrive.scan_ms = s_pixeldrive.failures = 0;
    s_pixeldrive.uploaded_frame = s_pixeldrive.scanned_frame = s_pixeldrive.fresh_scans = 0;
    s_pixeldrive.wait_ms = s_pixeldrive.write_ms = 0;
    s_pixeldrive.not_diffed = s_pixeldrive.not_continuous = s_pixeldrive.not_synced =
        s_pixeldrive.overrun = 0;
    s_pixeldrive.burst_frames = s_pixeldrive.burst_ms = 0;
    s_pixeldrive.tb.stats = (struct fi_pd_stats){0};
  } else if (argc == 3 && strcmp(argv[1], "budget") == 0 && v[0] >= 1 && v[0] <= 255) {
    fi_pd_set_budget(&s_pixeldrive.tb, (uint8_t)v[0]);
  } else if (argc == 4 && strcmp(argv[1], "frames") == 0 && v[0] >= 1 && v[0] <= 63 && v[1] >= 1 &&
             v[1] <= 63) {
    s_pixeldrive.seq.cfg.frames_black = (uint8_t)v[0];
    s_pixeldrive.seq.cfg.frames_white = (uint8_t)v[1];
  } else if (argc == 3 && strcmp(argv[1], "clock") == 0 && v[0] <= 0x3f) {
    s_pixeldrive.seq.cfg.u.uc.pll_scan = (uint8_t)v[0];
    // The UC8179 runs its scans on the panel's own clock until one is asked for
    if (!s_pixeldrive.seq.cfg.u.uc.set_pll) {
      s_pixeldrive.seq.cfg.u.uc.set_pll = true;
      s_pixeldrive.seq.cfg.u.uc.pll_idle = 0x06;
    }
  } else if (argc == 3 && strcmp(argv[1], "pfs") == 0 && v[0] <= 0xff) {
    s_pixeldrive.seq.cfg.u.uc.pfs = (uint8_t)v[0];
    s_pixeldrive.seq.entered = false;
  } else if (argc == 3 && strcmp(argv[1], "outside") == 0 && v[0] <= 1) {
    uc8279_x4_scan_outside(v[0] != 0);
  } else if (argc >= 4 && strcmp(argv[1], "x") == 0 && v[1] <= sizeof(s_extra.data)) {
    // x <register> <length> [first bytes]
    memset(&s_extra, 0, sizeof(s_extra));
    s_extra.cmd = (uint8_t)v[0];
    s_extra.len = (uint8_t)v[1];
    for (size_t i = 4; i < argc; i++) {
      s_extra.data[i - 4] = (uint8_t)v[i - 2];
    }
  } else if (argc >= 2 && strcmp(argv[1], "live") == 0 && epd->state->uc8179) {
    // live: blocks written during the refresh. live 1: before it, as a control.
    uint32_t busy_ms = 0;
    ret = prv_live_test(epd, argc == 3 && v[0] == 1, &busy_ms);
    pbl_shell_print(sh, "live test: refresh ran %u ms, result %d", (unsigned)busy_ms, ret);
  } else if (argc == 3 && strcmp(argv[1], "extra") == 0 && v[0] <= 15) {
    s_pixeldrive.tb.cfg.turn_extra = (uint8_t)v[0];
  } else if (argc == 3 && strcmp(argv[1], "limit") == 0) {
    s_pixeldrive.seq.cfg.upload_limit = (uint32_t)v[0];
  } else if (argc != 1) {
    ret = -EINVAL;
  }
  const struct fi_pd_stats stats = s_pixeldrive.tb.stats;
  const struct fi_pd_panel_config cfg = s_pixeldrive.seq.cfg;
  unsigned fresh_scans = s_pixeldrive.fresh_scans;
  unsigned budget = s_pixeldrive.tb.cfg.budget;
  bool valid = fi_pd_valid(&s_pixeldrive.tb);
  unsigned active = (unsigned)s_pixeldrive.tb.active;
  prv_unlock();
  pbl_mutex_unlock(&state->lock);
  if (ret != 0) {
    pbl_shell_error(sh,
                    "pixeldrive [on|off|reset|budget <scans>|frames <black> <white>|"
                    "clock <pll>|limit <bytes>]");
    return ret;
  }

  pbl_shell_print(sh, "PixelDrive %s%s: %u scans a pixel, %u black and %u white frames a scan",
                  s_pixeldrive.enabled ? "on" : "off",
                  valid ? "" : " (waiting for a stock refresh)", budget, cfg.frames_black,
                  cfg.frames_white);
  pbl_shell_print(sh, "scan clock 0x%02x, upload limit %u bytes a scan, %u tiles in flight",
                  cfg.u.uc.pll_scan, (unsigned)cfg.upload_limit, active);
  pbl_shell_print(sh, "%s",
                  s_pixeldrive.exact ? (s_pixeldrive.tb.mem.count != nullptr
                                            ? "a bit and a counter a pixel, in external RAM"
                                            : "a bit a pixel, in external RAM")
                                     : "a bit per 2x2 pixels, for 254 tiles at a time");
  unsigned rate = s_pixeldrive.burst_ms
                      ? (unsigned)(s_pixeldrive.burst_frames * 10000U / s_pixeldrive.burst_ms)
                      : 0U;
  pbl_shell_print(sh, "%u frames, %u.%u a second within bursts", (unsigned)s_pixeldrive.frames,
                  rate / 10U, rate % 10U);
  pbl_shell_print(sh,
                  "left to the stock waveforms: %u not a watchface frame, %u not diffed, "
                  "%u before a stock refresh",
                  (unsigned)s_pixeldrive.not_continuous, (unsigned)s_pixeldrive.not_diffed,
                  (unsigned)s_pixeldrive.not_synced);
  pbl_shell_print(sh, "%u scans, %u ms each with their uploads, %u failures, %u overruns",
                  (unsigned)s_pixeldrive.scans,
                  s_pixeldrive.scans ? (unsigned)(s_pixeldrive.scan_ms / s_pixeldrive.scans) : 0U,
                  (unsigned)s_pixeldrive.failures, (unsigned)s_pixeldrive.overrun);
  pbl_shell_print(sh, "%u scans carried a new submitted frame", fresh_scans);
  pbl_shell_print(sh, "of that %u ms the waveform and %u ms sending planes",
                  s_pixeldrive.scans ? (unsigned)(s_pixeldrive.wait_ms / s_pixeldrive.scans) : 0U,
                  s_pixeldrive.scans ? (unsigned)(s_pixeldrive.write_ms / s_pixeldrive.scans) : 0U);
  pbl_shell_print(sh, "%u plane bytes in %u windows, %u old plane rewrites, %u tiles driven whole",
                  (unsigned)stats.upload_bytes, (unsigned)stats.uploads, (unsigned)stats.restarts,
                  (unsigned)stats.whole_tiles);
  return 0;
}

PBL_SHELL_SUBCMD_ADD(sub_epd, pixeldrive, nullptr,
                     "PixelDrive [on|off|reset|budget N|frames B W|clock PLL|limit BYTES]",
                     prv_cmd_pixeldrive, 1, 10);
#endif

// --- SSD1677 ----------------------------------------------------------------
// The UltraChip path has a panel thread of its own. The SSD1677's refreshes end in an
// interrupt and a work item, so its scans get this thread: it scans while pixels are in
// flight and the stock path is at rest.

bool uc8279_pixeldrive_holds_panel(const struct pbl_display_ssd1677 *epd) {
  return s_pixeldrive.ready && prv_ssd(epd) &&
         (s_pixeldrive.ssd_shown || uc8279_pixeldrive_busy(epd));
}

static void prv_ssd_thread(void *arg) {
  const struct pbl_display_ssd1677 *epd = arg;
  struct pbl_display_ssd1677_state *state = epd->state;
  for (;;) {
    (void)pbl_sem_take(&state->frame_ready,
                       uc8279_pixeldrive_busy(epd) ? PBL_NO_WAIT : PBL_FOREVER);
    bool stepped = false;
    (void)pbl_mutex_lock(&state->lock, PBL_FOREVER);
    if (epaper_ssd_stock_idle(epd) && uc8279_pixeldrive_busy(epd)) {
      (void)uc8279_pixeldrive_step(epd);
      stepped = true;
    }
    pbl_mutex_unlock(&state->lock);
    // Whatever waits for the display lock gets it between scans: this thread would take it
    // straight back otherwise
    pbl_sleep_ms(stepped ? 1 : 5);
  }
}

int uc8279_pixeldrive_ssd_init(const struct pbl_display_ssd1677 *epd) {
  struct pbl_display_ssd1677_state *state = epd->state;
  pbl_sem_init(&state->frame_ready, 0, 1);
  uc8279_pixeldrive_init(epd);
  if (!s_pixeldrive.ready) {
    return 0;
  }
  const struct pbl_thread_attr attr = {
    .name = "PixelDrive",
    .entry = prv_ssd_thread,
    .arg = (void *)epd,
    .prio = CONFIG_KERNEL_MAIN_THREAD_PRIO,
    .privileged = true,
    .stack = state->panel_stack,
    .stack_size = sizeof(state->panel_stack),
  };
  return pbl_thread_create(&state->panel_thread, &attr);
}
