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

static void prv_ready_irq(void *arg) {
  struct pbl_display_ssd1677_state *s = arg;
  s->ready_edges++;
  pbl_sem_give(&s->panel_ready);
}

static int prv_ready(const struct pbl_display_ssd1677 *epd, bool refresh) {
  // BUSY is active low and can assert after the SPI transfer ends. A high
  // sample before assertion does not mean the waveform has completed.
  int ret = PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 0, 1, 100);
  // Short commands may finish before polling. A frame must assert BUSY
  // before its target can become the retained image for the next drive.
  if (refresh && ret) {
    return ret;
  }
  struct pbl_display_ssd1677_state *s = epd->state;
  if (!s->busy_irq_available)
    return PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 1, 1, 3000);

  pbl_sem_reset(&s->panel_ready);
  if (pbl_intc_enable(&s->busy_irq)) {
    s->busy_irq_available = false;
    return PBL_POLL_SLEEP_MS(pbl_gpio_get(&epd->busy) == 1, 1, 3000);
  }
  // Sample after arming to cover release between the SPI write and IRQ enable.
  const uint64_t end = pbl_uptime_ms() + 3000;
  while (pbl_gpio_get(&epd->busy) != 1) {
    uint64_t now = pbl_uptime_ms();
    if (now >= end)
      break;
    uint32_t wait = end - now > 250 ? 250 : end - now;
    if (pbl_sem_take(&s->panel_ready, PBL_MSEC(wait)) && pbl_gpio_get(&epd->busy) == 1)
      s->ready_fallbacks++;
  }
  (void)pbl_intc_disable(&s->busy_irq);
  return pbl_gpio_get(&epd->busy) == 1 ? 0 : -ETIMEDOUT;
}

static void prv_panel_thread(void *arg);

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
  epd->state->picco_frames = pbl_psram_alloc(2 * sizeof(struct ssd2677_frame));
  if (!epd->state->picco_frames)
    return -ENOMEM;
  struct pbl_display_ssd1677_state *state = epd->state;
  pbl_sem_init(&state->frame_ready, 0, 1);
  pbl_sem_init(&state->panel_ready, 0, 1);
  if (pbl_gpio_to_irq(&epd->busy, PBL_IRQ_TYPE_EDGE_RISING, &state->busy_irq) == 0 &&
      pbl_device_init(&state->busy_irq.intc->dev) == 0 &&
      pbl_intc_request(&state->busy_irq, prv_ready_irq, state) == 0)
    state->busy_irq_available = true;
  const struct pbl_thread_attr attr = {
    .name = "SSD2677",
    .entry = prv_panel_thread,
    .arg = (void *)epd,
    .prio = CONFIG_KERNEL_MAIN_THREAD_PRIO,
    .privileged = true,
    .stack = state->panel_stack,
    .stack_size = sizeof(state->panel_stack),
  };
  return pbl_thread_create(&state->panel_thread, &attr);
}

void ssd2677_submit(const struct pbl_display_ssd1677 *epd, const struct pbl_display_buffer *buf) {
  struct pbl_display_ssd1677_state *s = epd->state;
  struct ssd2677_frame *next = &s->picco_frames[1];
  memset(next->light, 0, sizeof(next->light));
  memset(next->dark, 0, sizeof(next->dark));
  s->picco_defer = buf->detail && buf->detail->prepare_grey;
  if (!buf->continuous && buf->detail && (buf->detail->grey || s->picco_defer)) {
    uint8_t cells[480 / 4];
    for (unsigned y = 0; y < 800; ++y) {
      if (buf->detail->row(buf->detail, y, cells))
        ssd2677_map_row(next, y, s->flip, cells);
    }
  }
  pbl_sem_give(&s->frame_ready);
}

static int prv_power_on(const struct pbl_display_ssd1677 *epd) {
  int ret = ssd1677_low_cmd(epd, 4, nullptr, 0);
  return ret ? ret : prv_ready(epd, false);
}

static int prv_drive(const struct pbl_display_ssd1677 *epd, const uint8_t *lut, bool clear) {
  const struct ssd2677_frame *old = epd->state->picco_frames;
  const struct ssd2677_frame *next = old + 1;
  const bool overlay = lut == s_grey;
  uint32_t start = pbl_uptime_ms();
  // FreeInk powers the SE0400 before uploading overlay data.
  int ret = overlay ? prv_power_on(epd) : 0;
  if (!ret)
    ret = ssd1677_low_cmd(epd, 0x10, nullptr, 0);
  for (unsigned i = 0; !ret && i < SSD2677_PLANE; i += 400) {
    for (unsigned k = 0; k < 400; k++) {
      unsigned j = i + k;
      uint8_t a = clear ? 0 : old->base[j], b = clear ? 255 : next->base[j];
      if (overlay) {
        a = next->light[j] & ~old->light[j];
        b = next->dark[j] & ~old->dark[j];
      }
      if (lut == s_fast && a != b)
        a |= (uint8_t)~b;
      epd->row[2 * k] = ssd2677_pair(a >> 4, b >> 4);
      epd->row[2 * k + 1] = ssd2677_pair(a, b);
    }
    ret = pbl_spi_write(&epd->spi, epd->row, 800);
  }
  if (!ret)
    ret = ssd1677_low_cmd(epd, 0x20, lut, sizeof(s_full));
  if (ret && !overlay)
    return ret;
  uint32_t sent = pbl_uptime_ms();
  const uint8_t zero = 0;
  if (!overlay)
    ret = prv_power_on(epd);
  if (!ret)
    ret = ssd1677_low_cmd(epd, 0x12, &zero, 1);
  if (!ret)
    ret = prv_ready(epd, true);
  int off = ssd1677_low_cmd(epd, 2, &zero, 1);
  // A failed SPI transfer can leave the analog supply on until the next frame.
  // Allow a partially delivered command to finish before retrying.
  for (unsigned retry = 0; off && retry < 2; ++retry) {
    pbl_sleep_ms(5);
    if (pbl_gpio_get(&epd->busy) == 1)
      off = ssd1677_low_cmd(epd, 2, &zero, 1);
  }
  if (!off)
    off = prv_ready(epd, false);
  uint32_t end = pbl_uptime_ms();
  epd->state->last_write_ms = sent - start;
  epd->state->last_refresh_ms = end - sent;
  return ret ? ret : off;
}

static int prv_present(const struct pbl_display_ssd1677 *epd) {
  struct pbl_display_ssd1677_state *s = epd->state;
  struct ssd2677_frame *old = s->picco_frames;
  struct ssd2677_frame *next = old + 1;
  if (s->need_half) {
    int ret = prv_drive(epd, s_full, true);
    if (ret)
      return ret;
    memset(old, 0, sizeof(*old));
    memset(old->base, 255, sizeof(old->base));
  }
  struct ssd2677_plan plan = ssd2677_prepare(old, next, s->picco_defer);
  if (!s->need_half && !plan.changed && !plan.overlay)
    return 0;
  // Sparse menus change far fewer bytes than a book page. Reserve the
  // shortest drive for changes the size of a cursor or status icon.
  const uint8_t *lut = plan.changed > SSD2677_PLANE / 64 ? s_fast : s_mode3;
  int ret = 0;
  if (s->need_half || plan.changed)
    ret = prv_drive(epd, s->need_half ? s_full : lut, false);
  if (!ret && plan.overlay)
    ret = prv_drive(epd, s_grey, false);
  s->need_half = ret != 0;
  if (!ret) {
    memcpy(old, next, sizeof(*old));
#ifdef CONFIG_SHELL
    uint32_t now = pbl_uptime_ms();
    pbl_irq_lock();
    if (s->completed_updates++ == 0)
      s->first_update_ms = now;
    s->last_update_ms = now;
    s->picco_changed = plan.changed;
    s->picco_overlays += plan.overlay;
    pbl_irq_unlock();
#endif
  }
  return ret;
}

static void prv_panel_thread(void *arg) {
  const struct pbl_display_ssd1677 *epd = arg;
  for (;;) {
    pbl_sem_take(&epd->state->frame_ready, PBL_FOREVER);
    int ret = prv_present(epd);
    pbl_display_complete(&epd->disp, ret);
  }
}
