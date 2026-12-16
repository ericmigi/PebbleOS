/* SPDX-License-Identifier: Apache-2.0 */

#include "ssd2677.h"

#include "epd_probe.h"
#include "ssd1677_fast.h"
#include "ssd2677_luts.h"

#include <errno.h>
#include <string.h>

#include <pbl/kernel/irq.h>
#include <pbl/kernel/time.h>
#include <pbl/system/psram.h>

// SE0400NQW47 factory register sequence, as identified by FreeInk.
static const struct {
  uint8_t reg, len, data[9];
} s_init[] = {
  {0x00, 2, {0x27, 0x09}},
  {0x83, 9, {0, 0, 3, 0x1f, 0, 0xc8, 2, 0xa8, 1}},
  {0x01, 6, {7, 0xf0, 0x22, 0x20, 0x78, 0x22}},
  {0x06, 4, {0x0f, 0x8b, 0x93, 0xc1}},
  {0xe7, 1, {0xc1}},
  {0x50, 1, {0x77}},
  {0x62, 8, {0x98, 0x98, 0x98, 0x75, 0xca, 0xb2, 0x98, 0x7e}},
  {0xe0, 1, {0x10}},
  {0x65, 4, {0, 0, 0, 0}},
  {0x30, 1, {4}},
  {0x82, 1, {0x28}},
  {0xe9, 1, {1}},
};

static int prv_ready(const struct pbl_display_ssd1677 *epd, bool refresh) {
  // BUSY is active low and can assert after the SPI transfer ends. A high
  // sample before assertion does not mean the waveform has completed.
  int ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 0, 1, 100);
  // Short commands may finish before polling. A frame must assert BUSY
  // before its target can become the retained image for the next drive.
  if (refresh && ret) {
    return ret;
  }
  return PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 1, 1, 3000);
}

int ssd2677_probe(const struct pbl_display_ssd1677 *epd) {
  if (!epd->probe_restore || !pbl_gpio_is_connected(&epd->probe_data) ||
      !pbl_gpio_is_connected(&epd->probe_clock))
    return -EINVAL;
  const struct pbl_pinctrl pins = PBL_PINCTRL(epd->probe_restore, nullptr, 0);
  uint8_t id[3] = {0};
  pbl_sem_take(&epd->spi.bus->state->lock, PBL_FOREVER);
  pbl_gpio_set(&epd->reset, true);
  pbl_sleep_ms(10);
  pbl_gpio_set(&epd->reset, false);
  pbl_sleep_ms(40);
  epd_probe_reg(epd, 0x70, id, sizeof(id));
  int ret = pbl_pinctrl_select_state(&pins, PBL_PINCTRL_STATE_DEFAULT);
  pbl_sem_give(&epd->spi.bus->state->lock);
  if (ret || memcmp(id, "\x07\x01\x01", 3))
    return ret;
  if (!epd->quarter || epd->scale != 1 || epd->disp.props.width != 480 ||
      epd->disp.props.height != 800)
    return -ENOTSUP;
  for (unsigned i = 0; i < sizeof(s_init) / sizeof(s_init[0]); i++) {
    ret = ssd1677_low_cmd(epd, s_init[i].reg, s_init[i].data, s_init[i].len);
    if (ret)
      return ret;
    if (!i)
      pbl_sleep_ms(10);
  }
  ret = prv_ready(epd, false);
  if (ret)
    return ret;
  epd->state->picco_frames = pbl_psram_alloc(2 * SSD2677_PLANE);
  return epd->state->picco_frames ? 0 : -ENOMEM;
}

// Each pixel carries its previous level in bit 1 and its target in bit 0.
static uint8_t prv_pair(uint8_t old, uint8_t next) {
  static const uint8_t spread[] = {0, 1, 4, 5, 16, 17, 20, 21, 64, 65, 68, 69, 80, 81, 84, 85};
  return (spread[old & 15] << 1) | spread[next & 15];
}

static int prv_drive(const struct pbl_display_ssd1677 *epd, const uint8_t *lut, bool clear) {
  uint8_t *old = epd->state->picco_frames;
  const uint8_t *next = old + SSD2677_PLANE;
  uint32_t start = pbl_uptime_ms();
  int ret = ssd1677_low_cmd(epd, 0x10, nullptr, 0);
  for (unsigned i = 0; !ret && i < SSD2677_PLANE; i += 400) {
    for (unsigned k = 0; k < 400; k++) {
      uint8_t a = clear ? 0 : old[i + k], b = clear ? 255 : next[i + k];
      if (lut == s_fast && a != b)
        a |= (uint8_t)~b;
      epd->row[2 * k] = prv_pair(a >> 4, b >> 4);
      epd->row[2 * k + 1] = prv_pair(a, b);
    }
    ret = pbl_spi_write(&epd->spi, epd->row, 800);
  }
  if (!ret)
    ret = ssd1677_low_cmd(epd, 0x20, lut, sizeof(s_full));
  if (ret)
    return ret;
  uint32_t sent = pbl_uptime_ms();
  const uint8_t zero = 0;
  ret = ssd1677_low_cmd(epd, 4, nullptr, 0);
  if (!ret)
    ret = prv_ready(epd, false);
  if (!ret)
    ret = ssd1677_low_cmd(epd, 0x12, &zero, 1);
  if (!ret)
    ret = prv_ready(epd, true);
  int off = ssd1677_low_cmd(epd, 2, &zero, 1);
  if (!off)
    off = prv_ready(epd, false);
  uint32_t end = pbl_uptime_ms();
  epd->state->last_write_ms = sent - start;
  epd->state->last_refresh_ms = end - sent;
  return ret ? ret : off;
}

int ssd2677_present(const struct pbl_display_ssd1677 *epd) {
  struct pbl_display_ssd1677_state *s = epd->state;
  uint8_t *old = s->picco_frames;
  const uint8_t *next = old + SSD2677_PLANE;
  const uint8_t *lut = s_full;
  unsigned changed = 0;
  if (s->need_half) {
    int ret = prv_drive(epd, s_full, true);
    if (ret)
      return ret;
    memset(old, 255, SSD2677_PLANE);
  } else {
    for (unsigned i = 0; i < SSD2677_PLANE; i++)
      changed += old[i] != next[i];
    if (!changed)
      return 0;
    // Sparse menus change far fewer bytes than a book page. Reserve the
    // shortest drive for changes the size of a cursor or status icon.
    lut = changed > SSD2677_PLANE / 64 ? s_fast : s_mode3;
  }
  int ret = prv_drive(epd, lut, false);
  s->need_half = ret != 0;
  if (!ret) {
    memcpy(old, next, SSD2677_PLANE);
#ifdef CONFIG_SHELL
    uint32_t now = pbl_uptime_ms();
    pbl_irq_lock();
    if (s->completed_updates++ == 0)
      s->first_update_ms = now;
    s->last_update_ms = now;
    s->picco_changed = changed;
    pbl_irq_unlock();
#endif
  }
  return ret;
}
