/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "uc8279_x4.h"

#include "geometry.h"
#include "uc8279_x4_cursor.h"
#include "uc8279_x4_pixeldrive.h"

#include <errno.h>
#include <string.h>

#include <pbl/crc/crc.h>
#include <pbl/drivers/pinctrl.h>
#include <pbl/kernel/delay.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>

#ifndef CONFIG_DISPLAY_UC8279_SIM
static void prv_probe_reg(const struct pbl_display_ssd1677 *epd, uint8_t cmd, uint8_t *data,
                          size_t count) {
  const struct pbl_gpio *sda = &epd->probe_data;
  const struct pbl_gpio *clk = &epd->probe_clock;
  const struct pbl_gpio *cs = &epd->spi.bus->cs_gpios[epd->spi.cs];

  (void)pbl_gpio_configure(clk, PBL_GPIO_OUTPUT_LOW);
  (void)pbl_gpio_configure(sda, PBL_GPIO_OUTPUT_LOW);
  (void)pbl_gpio_set(&epd->dc, false);
  (void)pbl_gpio_set(cs, true);
  for (unsigned i = 0; i < 8; i++, cmd <<= 1) {
    (void)pbl_gpio_set(sda, (cmd & 0x80U) != 0U);
    pbl_busy_wait_us(1);
    (void)pbl_gpio_set(clk, true);
    pbl_busy_wait_us(1);
    (void)pbl_gpio_set(clk, false);
  }
  (void)pbl_gpio_set(&epd->dc, true);
  (void)pbl_gpio_configure(sda, PBL_GPIO_INPUT);
  for (size_t i = 0; i < count; i++) {
    uint8_t value = 0;
    for (unsigned j = 0; j < 8; j++) {
      pbl_busy_wait_us(1);
      value = (value << 1) | (pbl_gpio_get(sda) > 0);
      (void)pbl_gpio_set(clk, true);
      pbl_busy_wait_us(1);
      (void)pbl_gpio_set(clk, false);
    }
    data[i] = value;
  }
  (void)pbl_gpio_set(cs, false);
}
#endif

int uc8279_x4_probe(const struct pbl_display_ssd1677 *epd) {
#ifdef CONFIG_DISPLAY_UC8279_SIM
  // The model is a UC8279 of the variant with local text refinement
  epd->state->panel_id[0][3] = epd->state->panel_id[1][3] = 0x68;
  epd->state->uc8279 = true;
  return 0;
#else
  if (!pbl_gpio_is_connected(&epd->probe_data)) {
    return 0;
  }
  if (!pbl_gpio_is_connected(&epd->probe_clock) || epd->probe_restore == nullptr) {
    return -EINVAL;
  }
  const struct pbl_pinctrl pins = PBL_PINCTRL(epd->probe_restore, nullptr, 0);

  (void)pbl_sem_take(&epd->spi.bus->state->lock, PBL_FOREVER);
  for (unsigned i = 0; i < 2; i++) {
    (void)pbl_gpio_set(&epd->reset, true);
    pbl_sleep_ms(i == 0 ? 1 : 50);
    (void)pbl_gpio_set(&epd->reset, false);
    pbl_sleep_ms(30);
    prv_probe_reg(epd, 0x71, &epd->state->panel_id[i][0], 1);
    prv_probe_reg(epd, 0x70, &epd->state->panel_id[i][1], 5);
  }
  const uint8_t *first = epd->state->panel_id[0];
  const uint8_t *second = epd->state->panel_id[1];
  uint8_t id = first[3];
  const bool uc8279 = id == 2 || id == 3 || id == 0x41 || id == 0x42 || (id >= 0x67 && id <= 0x69);
  // 0x01 and 0x40 are the UC8179. An UltraChip part with any other id is taken for one too,
  // as the FreeInk SDK's detection takes it.
  const bool uc8179 = !uc8279;
  bool known = true;
  bool driven = (first[0] & 1U) && first[0] != 0xff && memcmp(first + 1, first + 2, 4) != 0;
  int ret = pbl_pinctrl_select_state(&pins, PBL_PINCTRL_STATE_DEFAULT);
  pbl_sem_give(&epd->spi.bus->state->lock);
  if (ret != 0) {
    return ret;
  }
  if (!driven) {
    return 0;
  }
  if (memcmp(first, second, 6) != 0) {
    return -EIO;
  }
  if (!known || !epd->quarter || epd->panel_height != 800 || epd->panel_width != 480) {
    return -ENOTSUP;
  }
  epd->state->uc8279 = true;
  epd->state->uc8179 = uc8179;
  return 0;
#endif
}

struct uc_command {
  uint8_t command;
  uint8_t length;
  uint8_t data[9];
};

static int prv_uc_command_list(const struct pbl_display_ssd1677 *epd, const struct uc_command *list,
                               size_t count) {
  for (size_t i = 0; i < count; i++) {
    int ret = epaper_write_command(epd, list[i].command, list[i].data, list[i].length);
    if (ret != 0) {
      return ret;
    }
  }
  return 0;
}

// The registers the two controllers set differently around a stock refresh. The UC8179
// scans its gates the other way: with the scan direction flipped it takes the UC8279's rows.
static int prv_select_otp(const struct pbl_display_ssd1677 *epd) {
  const uint8_t psr[] = {0x17, epd->state->uc8179 ? 0x0a : 0x4d};
  return epaper_write_command(epd, 0x00, psr, sizeof(psr));
}

static int prv_data_interval(const struct pbl_display_ssd1677 *epd, bool partial) {
  if (epd->state->uc8179) {
    static const uint8_t cdi[] = {0x29, 0x07};
    return epaper_write_command(epd, 0x50, cdi, sizeof(cdi));
  }
  const uint8_t cdi = partial ? 0xd7 : 0x97;
  return epaper_write_command(epd, 0x50, &cdi, 1);
}

// The UC8179's border setting between refreshes
static int prv_idle_interval(const struct pbl_display_ssd1677 *epd) {
  static const uint8_t cdi[] = {0xa9, 0x07};
  return epd->state->uc8179 ? epaper_write_command(epd, 0x50, cdi, sizeof(cdi)) : 0;
}

static int prv_update_bw(const struct pbl_display_ssd1677 *epd,
                         const struct pbl_display_buffer *buf, uint16_t y0, uint16_t y1);

// A frame for the stock waveforms, once the pixels still in flight have landed
static void prv_panel_update(const struct pbl_display_ssd1677 *epd) {
  struct pbl_display_ssd1677_state *state = epd->state;
  (void)uc8279_pixeldrive_finish(epd, state->next_frame.diffed);
  int ret = state->next_grey
                ? uc8279_x4_finish_grey(epd, &state->next_frame)
                : prv_update_bw(epd, &state->next_frame, state->next_y0, state->next_y1);
#ifdef CONFIG_DISPLAY_UC8279_LOCAL_TEXT
  bool keep = !ret && state->panel_id[0][3] == 0x68 && state->next_frame.system_ui;
  uc8279_cursor_remember(&state->next_frame, keep);
  if (!keep) {
    state->cursor_pending = false;
  }
#endif
  uc8279_pixeldrive_synced(epd, &state->next_frame, ret == 0);
  pbl_mutex_unlock(&state->lock);
  pbl_display_complete(&epd->disp, ret);
}

static void prv_panel_thread(void *arg) {
  const struct pbl_display_ssd1677 *epd = arg;
  struct pbl_display_ssd1677_state *state = epd->state;
  for (;;) {
    // Pixels in flight are scanned whether or not a frame comes
    (void)pbl_sem_take(&state->frame_ready,
                       uc8279_pixeldrive_busy(epd) ? PBL_NO_WAIT : PBL_FOREVER);
    (void)pbl_mutex_lock(&state->lock, PBL_FOREVER);
    if (state->next_pending) {
      state->next_pending = false;
      prv_panel_update(epd);
      continue;
    }
    if (uc8279_pixeldrive_busy(epd) && uc8279_pixeldrive_step(epd) != 0) {
      // The planes are unknown: show the framebuffer with a clean refresh
      struct pbl_display_buffer buf = {
        .data = (uint8_t *)uc8279_pixeldrive_frame(),
        .pitch = (epd->disp.props.width + 7U) / 8U,
        .continuous = true,
      };
      int ret = buf.data ? prv_update_bw(epd, &buf, 0, epd->disp.props.height - 1U) : -EIO;
      uc8279_pixeldrive_synced(epd, &buf, ret == 0);
    }
    pbl_mutex_unlock(&state->lock);
  }
}

int uc8279_x4_init(const struct pbl_display_ssd1677 *epd) {
  static const struct uc_command init[] = {
    {0x00, 2, {0x37, 0x4d}},             // Panel setting
    {0x61, 4, {0x03, 0x20, 0x02, 0x58}}, // Resolution: 800x600
    {0x65, 4, {0, 0, 0, 0}},             // Gate/source start
    {0x03, 1, {0x20}},                   // Power-off sequence
    {0x30, 1, {0x0e}},                   // PLL
    {0xe1, 1, {0x02}},                   // Gate scan
  };
  static const struct uc_command init_uc8179[] = {
    {0x00, 2, {0x37, 0x0a}},             // Panel setting
    {0x61, 4, {0x03, 0x20, 0x02, 0x58}}, // Resolution: 800x600
    {0x65, 4, {0, 0, 0, 0}},             // Gate/source start
    {0x03, 1, {0x20}},                   // Power-off sequence
    {0x06, 4, {0x25, 0x25, 0x3c, 0x25}}, // Booster soft start
    {0xe1, 1, {0x02}},                   // Gate scan
    {0xe3, 1, {0x22}},                   // Power saving
  };
  int ret = epd->state->uc8179 ? prv_uc_command_list(epd, init_uc8179, PBL_ARRAY_SIZE(init_uc8179))
                               : prv_uc_command_list(epd, init, PBL_ARRAY_SIZE(init));
  if (ret != 0) {
    return ret;
  }
  struct pbl_display_ssd1677_state *state = epd->state;
  pbl_sem_init(&state->frame_ready, 0, 1);
  uc8279_pixeldrive_init(epd);
  const struct pbl_thread_attr attr = {
    .name = "UC8279",
    .entry = prv_panel_thread,
    .arg = (void *)epd,
    // A runnable app can outrank the system work queue for its entire animation.
    .prio = CONFIG_KERNEL_MAIN_THREAD_PRIO,
    .privileged = true,
    .stack = state->panel_stack,
    .stack_size = sizeof(state->panel_stack),
  };
  return pbl_thread_create(&state->panel_thread, &attr);
}

int uc8279_x4_wait(const struct pbl_display_ssd1677 *epd) {
  pbl_sleep_ms(2);
  return PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 1, 1, 5000U);
}

int uc8279_x4_power_off(const struct pbl_display_ssd1677 *epd) {
  if (!epd->state->powered && !epd->state->power_off_pending) {
    return 0;
  }
  int ret = epaper_write_command(epd, 0x02, nullptr, 0);
  if (ret == 0) {
    ret = uc8279_x4_wait(epd);
  }
  epd->state->powered = false;
  epd->state->power_off_pending = ret != 0;
  return ret;
}

// Hash the tile in one call. Gather short rows separately so the common four-byte
// case is a fixed-size copy even when the packed framebuffer pitch is unaligned.
uint32_t uc8279_x4_tile_crc(const uint8_t *data, unsigned pitch, unsigned bytes, unsigned rows) {
  uint8_t tile[32 * 4];
  if (bytes == 4) {
    for (unsigned r = 0; r < rows; ++r) {
      memcpy(tile + 4 * r, data + r * pitch, 4);
    }
  } else {
    for (unsigned r = 0; r < rows; ++r) {
      memcpy(tile + bytes * r, data + r * pitch, bytes);
    }
  }
#ifdef CONFIG_SOC_ESP32S3
  // esp32s3.rom.ld: crc32_le, also exported as esp_rom_crc32_le.
  return ((uint32_t (*)(uint32_t, const uint8_t *, uint32_t))0x40001c98U)(0, tile, bytes * rows);
#else
  return pbl_crc32(0, tile, bytes * rows);
#endif
}

// Keep a bounded list for sparse RAM writes. The waveform always uses the union.
struct uc_dirty_regions {
  struct pbl_display_ssd1677_window rects[12];
  unsigned count;
  uint16_t tiles[25];
#ifdef CONFIG_SHELL
  unsigned saved_per_plane;
#endif
};

struct pbl_display_ssd1677_window uc8279_x4_scan_rect(const struct pbl_display_ssd1677 *epd,
                                                      unsigned left, unsigned top, unsigned right,
                                                      unsigned bottom) {
  struct display_geometry g = {
    epd->disp.props.width, epd->disp.props.height, epd->panel_width, epd->panel_height, epd->scale,
    epd->quarter
  };
  uint32_t x0, y0, x1, y1;
  display_geometry_scan_pos(&g, epd->state->flip, left, top, 0, 0, &x0, &y0);
  display_geometry_scan_pos(&g, epd->state->flip, right, bottom, epd->scale - 1U, epd->scale - 1U,
                            &x1, &y1);
  return (struct pbl_display_ssd1677_window){
    .x0 = PBL_MIN(x0, x1) / 8U,
    .x1 = PBL_MAX(x0, x1) / 8U,
    .y0 = PBL_MIN(y0, y1),
    .y1 = PBL_MAX(y0, y1),
  };
}

// Consecutive tile strips with identical coverage can share one RAM address setup.
static void prv_add_region(struct uc_dirty_regions *regions, struct pbl_display_ssd1677_window w) {
  if (regions->count > PBL_ARRAY_SIZE(regions->rects)) {
    return;
  }
  for (unsigned i = 0; i < regions->count; ++i) {
    struct pbl_display_ssd1677_window *r = &regions->rects[i];
    if (r->x0 == w.x0 && r->x1 == w.x1 && (r->y1 + 1 == w.y0 || w.y1 + 1 == r->y0)) {
      r->y0 = PBL_MIN(r->y0, w.y0);
      r->y1 = PBL_MAX(r->y1, w.y1);
      return;
    }
    if (r->y0 == w.y0 && r->y1 == w.y1 && (r->x1 + 1 == w.x0 || w.x1 + 1 == r->x0)) {
      r->x0 = PBL_MIN(r->x0, w.x0);
      r->x1 = PBL_MAX(r->x1, w.x1);
      return;
    }
  }
  if (regions->count < PBL_ARRAY_SIZE(regions->rects)) {
    regions->rects[regions->count] = w;
  }
  ++regions->count;
}

static unsigned prv_window_bytes(const struct pbl_display_ssd1677_window *w) {
  return (w->x1 - w->x0 + 1U) * (w->y1 - w->y0 + 1U);
}

// Find changed tiles even when the compositor invalidates the whole screen.
// On transfer failure need_half invalidates all checksums before the next update.
static bool prv_dirty_window(const struct pbl_display_ssd1677 *epd,
                             const struct pbl_display_buffer *buf, uint16_t y0, uint16_t y1,
                             struct pbl_display_ssd1677_window *window,
                             struct uc_dirty_regions *regions) {
  struct pbl_display_ssd1677_state *s = epd->state;
  const uint16_t width = epd->disp.props.width;
  const uint16_t height = epd->disp.props.height;
  uint16_t left = width, top = height, right = 0, bottom = 0;
  if (s->need_half) {
    y0 = 0;
    y1 = height - 1U;
  }
  for (unsigned y = y0 & ~31U; y <= y1; y += 32) {
    unsigned rows = PBL_MIN(32U, height - y);
    unsigned dirty = 0;
    for (unsigned x = 0; x < width; x += 32) {
      unsigned cols = PBL_MIN(32U, width - x);
      unsigned bytes = (cols + 7U) / 8U;
      const uint8_t *data = buf->data + y * buf->pitch + x / 8U;
      uint32_t crc = uc8279_x4_tile_crc(data, buf->pitch, bytes, rows);
      uint32_t *previous = &s->tile_crc[y / 32U][x / 32U];
      if (!s->need_half && *previous == crc) {
        continue;
      }
      *previous = crc;
      dirty |= 1U << (x / 32U);
      left = PBL_MIN(left, x);
      right = PBL_MAX(right, x + cols - 1U);
      top = PBL_MIN(top, y);
      bottom = PBL_MAX(bottom, y + rows - 1U);
    }
    regions->tiles[y / 32U] = (uint16_t)dirty;
    if (!s->need_half && dirty && regions->count <= PBL_ARRAY_SIZE(regions->rects)) {
      for (unsigned col = 0; dirty; ++col, dirty >>= 1) {
        if (!(dirty & 1U)) {
          continue;
        }
        const unsigned first = col;
        while (dirty & 2U) {
          ++col;
          dirty >>= 1;
        }
        prv_add_region(
            regions, uc8279_x4_scan_rect(epd, first * 32, y, PBL_MIN(width, (col + 1U) * 32U) - 1U,
                                         y + rows - 1U));
      }
    }
  }
  if (left > right) {
    return false;
  }
  *window = uc8279_x4_scan_rect(epd, left, top, right, bottom);
  bool sparse = regions->count > 1 && regions->count <= PBL_ARRAY_SIZE(regions->rects);
  if (sparse) {
    unsigned bytes = 0;
    for (unsigned i = 0; i < regions->count; ++i) {
      bytes += prv_window_bytes(&regions->rects[i]);
    }
    // Allow for each additional SPI command sequence and short row transfer.
    unsigned full_bytes = prv_window_bytes(window);
    sparse = bytes + (regions->count - 1U) * 256U < full_bytes;
#ifdef CONFIG_SHELL
    regions->saved_per_plane = full_bytes - bytes;
#endif
  }
  if (!sparse) {
    regions->rects[0] = *window;
    regions->count = 1;
  }
  return true;
}

// Whether a refresh scans the gates outside its partial window too
static bool s_scan_outside = true;

void uc8279_x4_scan_outside(bool outside) {
  s_scan_outside = outside;
}

int uc8279_x4_partial_window(const struct pbl_display_ssd1677 *epd,
                             const struct pbl_display_ssd1677_window *w) {
  uint16_t x0 = w->x0 * 8U, x1 = w->x1 * 8U + 7U;
  uint16_t y0 = w->y0 + 120U, y1 = w->y1 + 120U;
  const uint8_t coords[] = {x0 >> 8, x0, x1 >> 8, x1, y0 >> 8, y0, y1 >> 8, y1, s_scan_outside};
  int ret = epaper_write_command(epd, 0x91, nullptr, 0);
  return ret != 0 ? ret : epaper_write_command(epd, 0x90, coords, sizeof(coords));
}

static int prv_write_regions(const struct pbl_display_ssd1677 *epd, uint8_t command,
                             const uint8_t *frame, const struct uc_dirty_regions *regions) {
  for (unsigned i = 0; i < regions->count; ++i) {
    int ret = uc8279_x4_partial_window(epd, &regions->rects[i]);
    if (ret == 0) {
      ret = epaper_write_window(epd, command, frame, &regions->rects[i], false);
    }
    if (ret == 0 && i + 1 < regions->count) {
      ret = epaper_write_command(epd, 0x92, nullptr, 0);
    }
    if (ret != 0) {
      return ret;
    }
  }
  return 0;
}

static void prv_forget_repair(struct pbl_display_ssd1677_state *s) {
  memset(s->repair_tiles, 0, sizeof(s->repair_tiles));
  s->repair_pulses = 0;
  s->repair_armed = false;
}

// Write OLD for contiguous runs of marked framebuffer tiles in panel scan order.
static int prv_write_tile_runs(const struct pbl_display_ssd1677 *epd, const uint8_t *frame,
                               const uint16_t tile_rows[25], bool invert,
                               struct pbl_display_ssd1677_window *bounds, unsigned *tiles) {
  int ret = 0;
  for (unsigned row = 0; row < 25U && ret == 0; ++row) {
    unsigned bits = tile_rows[row];
    while (bits && ret == 0) {
      unsigned first = __builtin_ctz(bits);
      unsigned last = first;
      while (bits & (1U << (last + 1U))) {
        ++last;
      }
      unsigned strip = (1U << (last - first + 1U)) - 1U;
      bits &= ~(strip << first);
      struct pbl_display_ssd1677_window w = uc8279_x4_scan_rect(
          epd, first * 32U, row * 32U, PBL_MIN((last + 1U) * 32U, epd->disp.props.width) - 1U,
          PBL_MIN((row + 1U) * 32U, epd->disp.props.height) - 1U);
      if (bounds) {
        *tiles += last - first + 1U;
        bounds->x0 = PBL_MIN(bounds->x0, w.x0);
        bounds->y0 = PBL_MIN(bounds->y0, w.y0);
        bounds->x1 = PBL_MAX(bounds->x1, w.x1);
        bounds->y1 = PBL_MAX(bounds->y1, w.y1);
      }
      ret = uc8279_x4_partial_window(epd, &w);
      if (!ret) {
        ret = epaper_write_window(epd, 0x10, frame, &w, invert);
      }
      if (!ret) {
        ret = epaper_write_command(epd, 0x92, nullptr, 0);
      }
    }
  }
  return ret;
}

static int prv_drive_du(const struct pbl_display_ssd1677 *epd,
                        const struct pbl_display_ssd1677_window *bounds) {
  static const struct uc_command differential[] = {
    {0xe0, 1, {0x02}},
    {0xe5, 1, {0x5a}},
    {0x03, 1, {0x20}},
    {0xe1, 1, {0x02}},
  };
  int ret = prv_data_interval(epd, true);
  if (!ret) {
    ret = prv_uc_command_list(epd, differential, PBL_ARRAY_SIZE(differential));
  }
  if (!ret && !epd->state->powered) {
    ret = epaper_write_command(epd, 0x04, nullptr, 0);
    if (!ret) {
      ret = uc8279_x4_wait(epd);
    }
    if (!ret) {
      epd->state->powered = true;
      epd->state->power_off_pending = false;
    }
  }
  if (!ret) {
    ret = uc8279_x4_partial_window(epd, bounds);
  }
  if (!ret) {
    ret = prv_select_otp(epd);
  }
  if (!ret) {
    ret = epaper_write_command(epd, 0x12, nullptr, 0);
  }
  if (!ret) {
    ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 0, 1, 100);
  }
  if (!ret) {
    ret = uc8279_x4_wait(epd);
  }
  if (!ret) {
    ret = epaper_write_command(epd, 0x92, nullptr, 0);
  }
  if (!ret) {
    ret = prv_idle_interval(epd);
  }
  return ret;
}

#ifdef CONFIG_DISPLAY_UC8279_LOCAL_TEXT
static int prv_finish_cursor(const struct pbl_display_ssd1677 *epd,
                             const struct pbl_display_buffer *buf) {
  struct pbl_display_ssd1677_state *s = epd->state;
  int ret = uc8279_cursor_seed(epd, buf);
  s->cursor_pending = false;
  if (!ret) {
    ret = uc8279_x4_leave_grey(epd, buf);
  }
  if (ret) {
    s->need_half = true;
  } else {
    ++s->cursor_finishes;
    s->unsettled_pulses = 0;
  }
  return ret;
}

static int prv_menu_clean(const struct pbl_display_ssd1677 *epd, const uint8_t *frame) {
  struct pbl_display_ssd1677_state *s = epd->state;
  const struct pbl_display_ssd1677_window bounds =
      uc8279_x4_scan_rect(epd, 0, 0, epd->disp.props.width - 1U, epd->disp.props.height - 1U);
  uint32_t start = (uint32_t)pbl_uptime_ms();
  int ret = uc8279_x4_partial_window(epd, &bounds);
  if (!ret) {
    ret = epaper_write_window(epd, 0x10, frame, &bounds, true);
  }
  if (!ret) {
    ret = epaper_write_command(epd, 0x92, nullptr, 0);
  }
  if (!ret) {
    ret = epaper_write_frame(epd, 0x13, frame);
  }
  s->last_write_ms = (uint32_t)pbl_uptime_ms() - start;
  start = (uint32_t)pbl_uptime_ms();
  if (!ret) {
    ret = prv_drive_du(epd, &bounds);
    if (!ret) {
      s->completed_drives++;
      s->last_drive = UC8279_DRIVE_TRANSITION;
      s->last_window_width = (bounds.x1 - bounds.x0 + 1U) * 8U;
      s->last_window_height = bounds.y1 - bounds.y0 + 1U;
    }
  }
  s->last_refresh_ms = (uint32_t)pbl_uptime_ms() - start;
  start = (uint32_t)pbl_uptime_ms();
  if (!ret) {
    ret = epaper_write_frame(epd, 0x10, frame);
  }
  if (ret) {
    (void)epaper_write_command(epd, 0x92, nullptr, 0);
  }
  s->last_post_ms = (uint32_t)pbl_uptime_ms() - start;
  s->need_half = ret != 0;
  s->last_was_grey = false;
  if (!ret) {
    s->updates = 0;
    s->unsettled_pulses = 0;
    s->menu_clean_pending = false;
    ++s->menu_cleans;
  }
  s->idle_since_ms = (uint32_t)pbl_uptime_ms();
  if (s->powered && epd->power_off_ms) {
    (void)pbl_delayed_work_reschedule(&pbl_sys_workq, &s->idle, PBL_MSEC(epd->power_off_ms));
  }
  return ret;
}
#endif

// Both planes initially match the retained framebuffer. Seed only marked tile strips in OLD,
// fire the standard differential waveform once, then restore OLD to match NEW.
static int prv_repair(const struct pbl_display_ssd1677 *epd, const uint8_t *frame) {
  struct pbl_display_ssd1677_state *s = epd->state;
  struct pbl_display_ssd1677_window bounds = {.x0 = UINT16_MAX, .y0 = UINT16_MAX};
  unsigned tiles = 0;
  int ret = 0;
  for (unsigned pass = 0; pass < 2 && ret == 0; ++pass) {
    ret = prv_write_tile_runs(epd, frame, s->repair_tiles, !pass, pass ? nullptr : &bounds, &tiles);
    if (pass || ret || !tiles) {
      continue;
    }
    ret = prv_drive_du(epd, &bounds);
  }
  if (ret) {
    (void)epaper_write_command(epd, 0x92, nullptr, 0);
    s->need_half = true;
  } else if (tiles) {
    ++s->completed_drives;
    ++s->repair_drives;
    s->repaired_tiles += tiles;
    s->unsettled_pulses = 0;
  }
  prv_forget_repair(s);
  return ret;
}

#ifdef CONFIG_SHELL
#include <pbl/shell/shell.h>
#include <pbl/util/misc.h>

static int prv_cmd_repair(const struct pbl_shell *sh, size_t argc, char **argv) {
  struct pbl_display_ssd1677_state *s = nullptr;
  const struct pbl_device *dev;
  PBL_DEVICE_CLASS_FOREACH(&pbl_display_class, dev) {
    const struct pbl_display *disp = PBL_CONTAINER_OF(dev, const struct pbl_display, dev);
    if (pbl_device_is_ready(dev) && disp->ops == &pbl_display_ssd1677_ops) {
      s = PBL_CONTAINER_OF(disp, const struct pbl_display_ssd1677, disp)->state;
      if (s->uc8279) {
        break;
      }
    }
  }
  if (!s || !s->uc8279) {
    return -ENOTSUP;
  }
  pbl_mutex_lock(&s->lock, PBL_FOREVER);
  if (argc == 2) {
    if (!strcmp(argv[1], "off")) {
      s->repair_disabled = true;
      prv_forget_repair(s);
    } else if (!strcmp(argv[1], "on")) {
      s->repair_disabled = false;
    } else {
      pbl_mutex_unlock(&s->lock);
      return -EINVAL;
    }
  }
  pbl_shell_print(sh, "Watchface repair %s, %u completed, %u tiles, %u pending pulses",
                  s->repair_disabled ? "off" : "on", (unsigned)s->repair_drives,
                  (unsigned)s->repaired_tiles, (unsigned)s->repair_pulses);
  pbl_mutex_unlock(&s->lock);
  return 0;
}
PBL_SHELL_SUBCMD_ADD(sub_epd, repair, nullptr, "Watchface contrast repair [on|off]", prv_cmd_repair,
                     1, 1);

#ifndef CONFIG_DISPLAY_UC8279_SIM
// vcom [measure]: the VCOM the controller holds, or measures on the glass first
static int prv_cmd_vcom(const struct pbl_shell *sh, size_t argc, char **argv) {
  const struct pbl_display_ssd1677 *epd = nullptr;
  const struct pbl_device *dev;
  PBL_DEVICE_CLASS_FOREACH(&pbl_display_class, dev) {
    const struct pbl_display_ssd1677 *candidate =
        PBL_CONTAINER_OF(dev, const struct pbl_display_ssd1677, disp.dev);
    if (candidate->state->uc8279) {
      epd = candidate;
      break;
    }
  }
  if (epd == nullptr) {
    return -ENODEV;
  }
  struct pbl_display_ssd1677_state *state = epd->state;
  const struct pbl_pinctrl pins = PBL_PINCTRL(epd->probe_restore, nullptr, 0);
  int ret = 0;
  uint8_t value = 0;
  (void)pbl_mutex_lock(&state->lock, PBL_FOREVER);
  if (argc > 1) {
    if (!state->powered) {
      ret = epaper_write_command(epd, 0x04, nullptr, 0);
      if (ret == 0) {
        ret = uc8279_x4_wait(epd);
      }
      state->powered = ret == 0;
    }
    // Five seconds of measurement with the gates scanning and the sources at ground
    const uint8_t amv = 0x11;
    if (ret == 0) {
      ret = epaper_write_command(epd, 0x80, &amv, 1);
    }
    if (ret == 0) {
      pbl_sleep_ms(50);
      ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 1, 10, 12000U);
    }
  }
  if (ret == 0) {
    (void)pbl_sem_take(&epd->spi.bus->state->lock, PBL_FOREVER);
    prv_probe_reg(epd, 0x81, &value, 1);
    ret = pbl_pinctrl_select_state(&pins, PBL_PINCTRL_STATE_DEFAULT);
    pbl_sem_give(&epd->spi.bus->state->lock);
  }
  // A stock refresh starts from the registers it sets itself
  state->need_half = true;
  pbl_mutex_unlock(&state->lock);
  if (ret != 0) {
    return ret;
  }
  pbl_shell_print(sh, "VCOM register 0x%02x: -%u mV", value, 100U + 50U * (value & 0x7fU));
  return 0;
}

PBL_SHELL_SUBCMD_ADD(sub_epd, vcom, nullptr, "Read the panel's VCOM [measure]", prv_cmd_vcom, 1, 1);
#endif

static int prv_motion(const struct pbl_shell *sh, size_t argc, char **argv) {
  unsigned long frames = 0;
  bool fast = strcmp(argv[1], "fast") == 0;
  bool automatic = fast || strcmp(argv[1], "auto") == 0;
  if ((!automatic && pbl_shell_strtoul(argv[1], &frames)) || frames > 3 ||
      (argc > 2 && strcmp(argv[2], "text-clock") != 0)) {
    return -EINVAL;
  }
  const struct pbl_device *dev;
  PBL_DEVICE_CLASS_FOREACH(&pbl_display_class, dev) {
    const struct pbl_display *disp = PBL_CONTAINER_OF(dev, const struct pbl_display, dev);
    if (!pbl_device_is_ready(dev) || disp->ops != &pbl_display_ssd1677_ops) {
      continue;
    }
    const struct pbl_display_ssd1677 *epd =
        PBL_CONTAINER_OF(disp, const struct pbl_display_ssd1677, disp);
    struct pbl_display_ssd1677_state *state = epd->state;
    if (!state->uc8279 || state->panel_id[0][3] != 0x68) {
      return -ENOTSUP;
    }
    pbl_mutex_lock(&state->lock, PBL_FOREVER);
    state->measured_motion_drives = 0;
    state->motion_busy_ms = 0;
    state->motion_min_busy_ms = 0;
    state->motion_override = !automatic;
    state->motion_text_clock = argc > 2;
    state->pulse_frames = automatic ? (fast ? 1 : 3) : frames;
    state->motion_left = frames ? 96 : 0;
    pbl_mutex_unlock(&state->lock);
    if (automatic) {
      pbl_shell_print(sh, "Adaptive motion enabled (%u scan frames)", fast ? 1U : 3U);
      return 0;
    }
    pbl_shell_print(sh, "Motion pulse %u frames, limited to 96 small updates", (unsigned)frames);
    return 0;
  }
  return -ENODEV;
}

PBL_SHELL_SUBCMD_ADD(sub_epd, pulse, nullptr,
                     "Test paired transition pulses, 0=OTP, fast=low contrast, auto=balanced",
                     prv_motion, 2, 1);

#endif

static int prv_motion_draw(const struct pbl_display_ssd1677 *epd, unsigned frames, bool text_clock,
                           bool cursor) {
  const uint8_t reg[] = {0x37, 0x4d};
  int ret = epaper_write_command(epd, 0x00, reg, sizeof(reg));
  if (ret == 0 && text_clock) {
    const uint8_t pll = 0x0f; // X4 Pro factory text-AA scan clock
    ret = epaper_write_command(epd, 0x30, &pll, 1);
  }
  // Reuse the factory settle bank's transition polarities. Static pixels and VCOM stay idle.
  for (unsigned i = 0; i < 5 && ret == 0; ++i) {
    uint8_t bank[42] = {1, frames, 0, 0, 0, 1, 1};
    if (cursor) {
      // A recently saturated selection needs an extra black-to-white frame. All other
      // selectors hold during this final frame, with unchanged factory drive rails.
      bank[2] = i == 2U ? 0x81 : 0x01;
    }
    if (i == 2)
      bank[1] |= 0x80;
    if (i == 3)
      bank[1] |= 0x40;
    ret = epaper_write_command(epd, 0x20 + i, bank, sizeof(bank));
  }
  return ret ? ret : epaper_write_command(epd, 0x12, nullptr, 0);
}

static int prv_update_bw(const struct pbl_display_ssd1677 *epd,
                         const struct pbl_display_buffer *buf, uint16_t y0, uint16_t y1) {
  struct pbl_display_ssd1677_state *state = epd->state;
  static const struct uc_command partial_drive[] = {
    {0x03, 1, {0x20}}, // Partial-drive power-off sequence
    {0xe1, 1, {0x02}}, // Gate scan
  };
  if (buf->pitch != (epd->disp.props.width + 7U) / 8U) {
    return -EINVAL;
  }
  uint32_t start = (uint32_t)pbl_uptime_ms();
  struct pbl_display_ssd1677_window w = {0};
  struct uc_dirty_regions regions = {0};
  bool menu = false;
#ifdef CONFIG_DISPLAY_UC8279_LOCAL_TEXT
  menu = state->panel_id[0][3] == 0x68 && buf->system_ui && !state->motion_override;
#endif
  state->cursor_menu_frames += buf->system_ui;
  state->cursor_tags += buf->menu_navigation;
  if (!menu) {
    state->menu_clean_pending = false;
  }
  // A settle can still reference the outgoing face, even after the launcher has focus.
  // Scrub the first stock destination, including a new face's first undiffed frame.
  const bool scrub =
      state->pixeldrive_scrub_pending && !buf->settle && (!buf->continuous || !buf->diffed);
  if (scrub) {
    state->need_half = true;
  }
  if (!prv_dirty_window(epd, buf, y0, y1, &w, &regions)) {
#ifdef CONFIG_DISPLAY_UC8279_LOCAL_TEXT
    if (state->cursor_pending && !state->need_half && !buf->menu_navigation) {
      return prv_finish_cursor(epd, buf);
    }
    if (menu && state->menu_clean_pending && state->powered && !state->need_half) {
      return prv_menu_clean(epd, buf->data);
    }
#endif
    if (state->repair_armed && buf->continuous && !state->need_half && !state->last_was_grey &&
        state->powered) {
      return prv_repair(epd, buf->data);
    }
    if (!state->last_was_grey || state->next_retains_grey) {
      return 0;
    }
    // Retire the visible grey even when the old and new monochrome bases match.
    prv_forget_repair(state);
    return uc8279_x4_leave_grey(epd, buf);
  }
  state->repair_armed = false;
  // Leaving an animation: its short drives leave the ink of the tiles they touched unevenly
  // driven, which a differential refresh passes by. The clearing waveform evens it out.
  uint16_t handoff[PBL_ARRAY_SIZE(state->repair_tiles)] = {0};
  bool handoff_any = false;
  if (!buf->continuous && !state->need_half && !state->last_was_grey) {
    for (unsigned row = 0; row < PBL_ARRAY_SIZE(handoff); ++row) {
      handoff[row] = state->repair_tiles[row];
      handoff_any |= handoff[row] != 0U;
    }
  }
  if (!buf->continuous || state->need_half || state->last_was_grey) {
    prv_forget_repair(state);
  }
  bool partial =
      !state->need_half && (epd->full_interval == 0U || state->updates < epd->full_interval);
  // A legacy 144x168 watchface can animate across its entire doubled canvas.
  unsigned window_pixels = (w.x1 - w.x0 + 1U) * 8U * (w.y1 - w.y0 + 1U);
  bool rapid = false;
#ifdef CONFIG_TEXT_DETAIL
  // The compositor restores full contrast at idle on boards with text refinement.
  rapid = state->powered && start - state->idle_since_ms <= 250U;
#endif
  bool cursor = false;
#ifdef CONFIG_DISPLAY_UC8279_LOCAL_TEXT
  // Settled grey text already has synchronized monochrome RAM. Preview the new selection
  // against that base without waiting for the slower grey-to-mono settle waveform.
  if (buf->menu_navigation) {
    ++state->cursor_changed_tags;
    if (!menu || state->need_half || state->unsettled_pulses >= 96U) {
      ++state->cursor_state_rejects;
    } else {
      cursor = uc8279_cursor_preview(buf);
      state->cursor_size_rejects += !cursor;
    }
  }
  if (state->cursor_pending && !cursor && !state->need_half) {
    return prv_finish_cursor(epd, buf);
  }
  if (state->need_half) {
    state->cursor_pending = false;
    uc8279_cursor_reset();
  }
#endif
  if (!rapid && state->repair_pulses == 1U) {
    // An isolated short drive is not a burst. A later clock tick must not arm a repair.
    prv_forget_repair(state);
  }
  // The optional low-contrast profile permits a longer burst on very small windows.
  // Larger motion, idle refinement and the balanced profile retain the shorter cleaning interval.
  bool small_fast = !state->motion_override && state->pulse_frames == 1U && window_pixels <= 16384U;
  bool bounded = state->unsettled_pulses < (small_fast ? 256U : 96U);
  bool motion = state->motion_override ? state->motion_left != 0U : rapid && bounded;
  bool motion_window =
      state->panel_id[0][3] == 0x68 && motion && !state->need_half && window_pixels <= 160000U;
  // Menus can arrive within the animation window too, but have no watchface burst repair.
  // Use the stock differential drive for their partial updates.
  bool short_drive = cursor || (motion_window && !menu);
  bool text_clock = !state->motion_override || state->motion_text_clock;
  // A small clock tick can use the factory differential waveform indefinitely between
  // animations. Counting those ticks as short pulses forces a full-screen flash.
  bool clock_tick = !rapid && !state->motion_override && !state->need_half &&
                    !state->last_was_grey && window_pixels <= 16384U;
  bool continuous = buf->continuous && !state->need_half && !state->last_was_grey;
  partial = cursor || continuous || clock_tick ||
            ((partial || motion_window) && (bounded || !state->unsettled_pulses));
  // The same on the way between the system's screens and an app's or a watchface's
  // Experiment: why this refresh, and of which buffer
  extern void epaper_log_note(uint8_t flags, uint16_t tag);
  epaper_log_note((uint8_t)(0x80U | (buf->system_ui ? 1U : 0U) | (buf->continuous ? 2U : 0U) |
                            (buf->diffed ? 4U : 0U) | (buf->settle ? 8U : 0U) |
                            (state->need_half ? 0x10U : 0U) | (handoff_any ? 0x20U : 0U) |
                            (state->next_retains_grey ? 0x40U : 0U)),
                  (uint16_t)(uintptr_t)buf->data);
  const bool crossed = buf->system_ui != state->last_system_ui;
  state->last_system_ui = buf->system_ui;
  if ((handoff_any || crossed) && !cursor) {
    partial = false;
  }
  const struct uc_command drive[] = {
    {0xe0, 1, {0x02}},                  // Cascade
    {0xe5, 1, {partial ? 0x5a : 0x1e}}, // Temperature setting for OTP waveform
  };
  int ret = 0;
#ifdef CONFIG_DISPLAY_UC8279_LOCAL_TEXT
  // Rebaseline every visible tile once. A known, powered glass can be driven straight
  // to its destination; cold start and failed transfers retain the full clearing waveform.
  if (!cursor && menu && state->powered && !state->need_half &&
      (state->menu_clean_pending || !partial ||
       (epd->full_interval && state->updates >= epd->full_interval))) {
    return prv_menu_clean(epd, buf->data);
  }
#endif
  if (partial && !cursor && state->last_was_grey) {
    return uc8279_x4_leave_grey(epd, buf);
  }
  state->last_was_grey = false;
  if (partial) {
    state->last_window_width = (w.x1 - w.x0 + 1U) * 8U;
    state->last_window_height = w.y1 - w.y0 + 1U;
    ret = prv_write_regions(epd, 0x13, buf->data, &regions);
    if (ret == 0) {
      ret = epaper_write_command(epd, 0x92, nullptr, 0);
    }
  } else {
    state->last_window_width = epd->panel_height;
    state->last_window_height = epd->panel_width;
    // A failed scan may have left a partial window selected.
    ret = epaper_write_command(epd, 0x92, nullptr, 0);
    if (ret == 0) {
      ret = epaper_write_frame(epd, 0x13, buf->data);
    }
  }
  if (ret == 0 && !partial) {
    // OLD as the inverse of NEW, so the clearing waveform swings every pixel. Against an
    // all-white OLD a white pixel counts as white already and keeps whatever grey it has.
    const struct pbl_display_ssd1677_window all =
        uc8279_x4_scan_rect(epd, 0, 0, epd->disp.props.width - 1U, epd->disp.props.height - 1U);
    ret = uc8279_x4_partial_window(epd, &all);
    if (ret == 0) {
      ret = epaper_write_window(epd, 0x10, buf->data, &all, true);
    }
    int leave = epaper_write_command(epd, 0x92, nullptr, 0);
    if (ret == 0) {
      ret = leave;
    }
  }
  state->last_write_ms = (uint32_t)pbl_uptime_ms() - start;
  start = (uint32_t)pbl_uptime_ms();
  if (ret == 0) {
    ret = prv_data_interval(epd, partial);
  }
  if (ret == 0) {
    ret = prv_uc_command_list(epd, drive, PBL_ARRAY_SIZE(drive));
  }
  if (ret == 0 && !state->powered) {
    ret = epaper_write_command(epd, 0x04, nullptr, 0);
    if (ret == 0) {
      ret = uc8279_x4_wait(epd);
    }
    state->powered = ret == 0;
    if (state->powered) {
      state->power_off_pending = false;
    }
  }
  if (ret == 0 && partial) {
    ret = prv_uc_command_list(epd, partial_drive, PBL_ARRAY_SIZE(partial_drive));
    if (ret == 0) {
      ret = uc8279_x4_partial_window(epd, &w);
    }
  }
  if (ret == 0) {
    if (partial && short_drive) {
      if (state->motion_override) {
        state->motion_left--;
      }
      ret = prv_motion_draw(epd, state->pulse_frames ? state->pulse_frames : 3, text_clock, cursor);
    } else {
      // Select OTP after power on reloads panel defaults
      ret = prv_select_otp(epd);
      if (ret == 0) {
        ret = epaper_write_command(epd, 0x12, nullptr, 0);
      }
    }
  }
#ifdef CONFIG_SHELL
  uint32_t fired = (uint32_t)pbl_uptime_ms();
#endif
  if (ret == 0) {
    ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 0, 1, 100);
  }
  if (ret == 0) {
    ret = uc8279_x4_wait(epd);
  }
  if (ret == 0) {
    ret = prv_idle_interval(epd);
  }
  if (ret == 0) {
    state->completed_drives++;
    state->last_drive = partial ? UC8279_DRIVE_PARTIAL : UC8279_DRIVE_FULL;
    if (!partial) {
      prv_forget_repair(state);
      state->full_mono_drives++;
      state->unsettled_pulses = 0;
    } else if (short_drive) {
      state->unsettled_pulses++;
      state->motion_drives++;
      if (cursor) {
        state->cursor_pending = true;
        ++state->cursor_previews;
      }
      if (buf->continuous && !state->repair_disabled && rapid && !state->motion_override) {
        for (unsigned row = 0; row < PBL_ARRAY_SIZE(state->repair_tiles); ++row) {
          state->repair_tiles[row] |= regions.tiles[row];
        }
        state->repair_pulses = PBL_MIN(state->repair_pulses + 1U, 2U);
      }
#ifdef CONFIG_SHELL
      uint32_t busy = (uint32_t)pbl_uptime_ms() - fired;
      if (!state->measured_motion_drives || busy < state->motion_min_busy_ms) {
        state->motion_min_busy_ms = busy;
      }
      state->measured_motion_drives++;
      state->motion_busy_ms += busy;
#endif
      state->last_drive = UC8279_DRIVE_MOTION;
    }
  }
  state->last_refresh_ms = (uint32_t)pbl_uptime_ms() - start;
  if (partial && short_drive && text_clock) {
    const uint8_t normal_pll = 0x0e;
    int restore = epaper_write_command(epd, 0x30, &normal_pll, 1);
    if (!ret)
      ret = restore;
  }
  start = (uint32_t)pbl_uptime_ms();
  if (ret == 0 && partial) {
    ret = prv_write_regions(epd, 0x10, buf->data, &regions);
  } else if (ret == 0) {
    ret = epaper_write_frame(epd, 0x10, buf->data);
  }
  if (partial) {
    int leave = epaper_write_command(epd, 0x92, nullptr, 0);
    if (ret == 0) {
      ret = leave;
    }
  }
#ifdef CONFIG_SHELL
  if (ret == 0 && partial && regions.count > 1) {
    state->sparse_updates++;
    state->sparse_regions += regions.count;
    state->sparse_bytes_saved += regions.saved_per_plane * 2U;
  }
#endif
  state->last_post_ms = (uint32_t)pbl_uptime_ms() - start;
  state->need_half = ret != 0;
  // A stock differential tick between bursts restores the changing pixels. Retain the
  // pending idle cleanup for when the user leaves the watchface.
  if (ret == 0 && continuous && !rapid && !motion_window && state->unsettled_pulses) {
    state->unsettled_pulses = 1;
  }
  if (!ret) {
    if (scrub) {
      state->pixeldrive_scrub_pending = false;
    }
    state->updates = partial ? state->updates + 1U : 0U;
    if (!partial) {
      state->menu_clean_pending = false;
    }
  }
  state->idle_since_ms = (uint32_t)pbl_uptime_ms();
  if (state->powered && epd->power_off_ms != 0U) {
    (void)pbl_delayed_work_reschedule(&pbl_sys_workq, &state->idle, PBL_MSEC(epd->power_off_ms));
  }
  return ret;
}

void uc8279_x4_submit(const struct pbl_display_ssd1677 *epd, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  // The display class retains the framebuffer until completion. The descriptor is caller-owned.
  // The grey waveforms are the UC8279's tables
  epd->state->next_grey = buf->detail && buf->detail->grey && !epd->state->uc8179;
  epd->state->next_retains_grey = buf->detail != nullptr;
  epd->state->next_frame = *buf;
  epd->state->next_frame.detail = nullptr;
  epd->state->next_y0 = y0;
  epd->state->next_y1 = y1;
  epd->state->next_pending = true;
  pbl_sem_give(&epd->state->frame_ready);
}
