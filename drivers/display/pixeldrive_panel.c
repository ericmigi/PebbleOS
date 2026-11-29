/* SPDX-License-Identifier: MIT
 * MIT License
 *
 * Copyright (c) 2026 FreeInk
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

// PixelDrive scans. See pixeldrive_panel.h.

#include "pixeldrive_panel.h"

#include <string.h>

// UltraChip UC81xx
enum {
  UC_PSR = 0x00,
  UC_PWR = 0x01,
  UC_PFS = 0x03,
  UC_PON = 0x04,
  UC_DRF = 0x12,
  UC_LUT = 0x20,
  UC_PLL = 0x30,
  UC_CDI = 0x50,
  UC_VDCS = 0x82,
  UC_PTOUT = 0x92,
  UC_CCSET = 0xE0,
  UC_GATE_SCAN = 0xE1,
  UC_TSSET = 0xE5,
};
// Source rail of a waveform phase, two bits.
#define UC_RAIL_BLACK 1u
#define UC_RAIL_WHITE 2u

// Solomon SSD16xx
enum {
  SSD_GATE = 0x03,
  SSD_SOURCE = 0x04,
  SSD_ACTIVATE = 0x20,
  SSD_CTRL1 = 0x21,
  SSD_CTRL2 = 0x22,
  SSD_VCOM = 0x2C,
  SSD_LUT = 0x32,
  SSD_BORDER = 0x3C,
};
// Display update control 2: show with the waveform loaded, and that with the
// clock and analog supply switched on first.
#define SSD_SEQ_SCAN     0x0Cu
#define SSD_SEQ_POWER_ON 0xC0u

void fi_pd_panel_uc8279_x4(struct fi_pd_panel_config *cfg) {
  memset(cfg, 0, sizeof(*cfg));
  cfg->family = FI_PD_UC81XX;
  cfg->frames_black = 2;
  cfg->frames_white = 2;
  cfg->u.uc.lut = FI_PD_UC_LUT_RAIL_PER_PHASE;
  cfg->u.uc.psr[0] = 0x37;
  cfg->u.uc.psr[1] = 0x4D;
  // Its tables are 49 bytes; the bytes left unwritten keep running what they held.
  cfg->u.uc.lut_pad = 7;
  cfg->u.uc.lut_pad_all = true;
  // The values the stock firmware writes with its own register waveforms on
  // this panel. Without VCOM a held pixel is pushed a little by every scan,
  // and everything near a moving shape drifts to grey.
  cfg->u.uc.set_vdcs = true;
  cfg->u.uc.vdcs = 0x24;
  cfg->u.uc.pwr[0] = 0x17;
  cfg->u.uc.pwr[1] = 0x00;
  cfg->u.uc.pwr[2] = 0x78;
  cfg->u.uc.pwr[3] = 0x78;
  cfg->u.uc.pwr[4] = 0x14;
  cfg->u.uc.pwr_len = 5;
  cfg->u.uc.cdi[0] = 0xD7;
  cfg->u.uc.cdi_len = 1;
  cfg->u.uc.ccset = 0x02;
  cfg->u.uc.tsset = 0x5A;
  cfg->u.uc.pfs = 0x20;
  cfg->u.uc.gate_scan = 0x02;
  cfg->u.uc.set_pll = true;
  cfg->u.uc.pll_scan = 0x0F;
  cfg->u.uc.pll_idle = 0x0E;
}

void fi_pd_panel_uc8179_x4(struct fi_pd_panel_config *cfg) {
  memset(cfg, 0, sizeof(*cfg));
  cfg->family = FI_PD_UC81XX;
  cfg->frames_black = 2;
  cfg->frames_white = 2;
  cfg->u.uc.lut = FI_PD_UC_LUT_RAILS_FIRST;
  cfg->u.uc.lut_pad = 18;
  // The stock firmware's values for its own register waveforms on this panel:
  // +-15 V sources and VCOM at -2 V.
  cfg->u.uc.set_vdcs = true;
  cfg->u.uc.vdcs = 0x21; // -1.75 V, as an X4 Pro's controller measured its own panel
  cfg->u.uc.pwr[0] = 0x17;
  cfg->u.uc.pwr[1] = 0x07;
  cfg->u.uc.pwr[2] = 0x3F;
  cfg->u.uc.pwr[3] = 0x3F;
  cfg->u.uc.pwr[4] = 0x0D;
  cfg->u.uc.pwr_len = 5;
  // Measured on an X4 Pro: a scan is five frames longer than its waveform, so
  // it runs on the fastest clock; the panel's own waveforms need 50 Hz back.
  cfg->u.uc.set_pll = true;
  cfg->u.uc.pll_scan = 0x0F;
  cfg->u.uc.pll_idle = 0x06;
  cfg->u.uc.psr[0] = 0x3F;
  cfg->u.uc.psr[1] = 0x0A;
  // The panel's 0x29 without bit 3: with it the controller copies NEW over OLD
  // after every refresh, and a pixel is driven for one scan whatever its budget.
  cfg->u.uc.cdi[0] = 0x21;
  cfg->u.uc.cdi[1] = 0x07;
  cfg->u.uc.cdi_len = 2;
  cfg->u.uc.cdi_idle[0] = 0xA9;
  cfg->u.uc.cdi_idle[1] = 0x07;
  cfg->u.uc.cdi_idle_len = 2;
  cfg->u.uc.ccset = 0x02;
  cfg->u.uc.tsset = 0x5A;
  cfg->u.uc.pfs = 0x20;
  cfg->u.uc.gate_scan = 0x02;
}

void fi_pd_panel_uc8253_gdeq031t10(struct fi_pd_panel_config *cfg) {
  memset(cfg, 0, sizeof(*cfg));
  cfg->family = FI_PD_UC81XX;
  // The panel's own partial waveform drives a pixel for 20 frames at 50 Hz:
  // five scans of these make as much.
  cfg->frames_black = 4;
  cfg->frames_white = 4;
  cfg->u.uc.lut = FI_PD_UC_LUT_RAIL_PER_PHASE;
  // The panel's own setting with REG set
  cfg->u.uc.psr[0] = 0x3F;
  cfg->u.uc.psr[1] = 0x0D;
  // VCOM and KW are 56 bytes, the others 42
  cfg->u.uc.lut_pad = 14;
  cfg->u.uc.lut_pad_mask = 0x05;
  // The value in the panel's memory for its full waveform at room temperature
  cfg->u.uc.set_vdcs = true;
  cfg->u.uc.vdcs = 0x0F;
  cfg->u.uc.pwr[0] = 0x03;
  cfg->u.uc.pwr[1] = 0x10;
  cfg->u.uc.pwr[2] = 0x3F;
  cfg->u.uc.pwr[3] = 0x3F;
  cfg->u.uc.pwr[4] = 0x00;
  cfg->u.uc.pwr_len = 5;
  // 50 Hz, the clock of the panel's own waveforms. On a T-Deck Pro a scan is
  // two frames longer than its waveform whatever the clock, and above 100 Hz
  // (0x13) the ink stops answering: a line is too short to charge its pixels.
  cfg->u.uc.set_pll = true;
  cfg->u.uc.pll_scan = 0x09;
  cfg->u.uc.pll_idle = 0x09;
  cfg->u.uc.cdi[0] = 0xD7;
  cfg->u.uc.cdi_len = 1;
  cfg->u.uc.ccset = 0x02;
  cfg->u.uc.tsset = 0x79;
  cfg->u.uc.plain_enter = true;
  cfg->u.uc.planes_volatile = true;
}

void fi_pd_panel_ssd1677_x4(struct fi_pd_panel_config *cfg) {
  memset(cfg, 0, sizeof(*cfg));
  cfg->family = FI_PD_SSD16XX;
  cfg->frames_black = 2;
  cfg->frames_white = 2;
  // The frame rate and voltages of the panel's own fast waveform.
  cfg->u.ssd.frame_rate = 0x22;
  cfg->u.ssd.gate = 0x17;
  cfg->u.ssd.source[0] = 0x41;
  cfg->u.ssd.source[1] = 0xA8;
  cfg->u.ssd.source[2] = 0x32;
  cfg->u.ssd.vcom = 0x10;
  cfg->u.ssd.border = 0xC0;
  cfg->u.ssd.ctrl1_len = 1;
}

static uint8_t prv_frames(uint8_t frames) {
  return frames == 0 ? 1 : (frames > 63 ? 63 : frames);
}

void fi_pd_panel_uc_lut(const struct fi_pd_panel_config *cfg, unsigned index, uint8_t *lut) {
  const uint8_t black = prv_frames(cfg->frames_black);
  const uint8_t white = prv_frames(cfg->frames_white);
  const uint8_t total = black > white ? black : white;
  // Tables 2 and 3 drive, the others hold. Every table lasts `total` frames: a
  // direction with fewer drives first and holds for the rest.
  const uint8_t rail = index == 2 ? UC_RAIL_WHITE : (index == 3 ? UC_RAIL_BLACK : 0);
  const uint8_t drive = index == 2 ? white : (index == 3 ? black : 0);

  memset(lut, 0, FI_PD_UC_LUT_BYTES);
  if (cfg->u.uc.lut == FI_PD_UC_LUT_RAIL_PER_PHASE) {
    lut[0] = 1;
    lut[1] = rail ? (uint8_t)((rail << 6) | drive) : total;
    lut[2] = rail ? (uint8_t)(total - drive) : 0;
    lut[5] = 1;
    lut[6] = 1;
  } else {
    lut[0] = (uint8_t)(rail << 6);
    lut[1] = rail ? drive : total;
    lut[2] = rail ? (uint8_t)(total - drive) : 0;
    lut[5] = 1;
  }
}

void fi_pd_panel_ssd_lut(const struct fi_pd_panel_config *cfg, uint8_t *lut) {
  const uint8_t black = prv_frames(cfg->frames_black);
  const uint8_t white = prv_frames(cfg->frames_white);
  const uint8_t both = black < white ? black : white;

  // A voltage pattern per pixel class, (OLD << 1) | NEW, two bits a phase from
  // the top: 01 towards black, 10 towards white. Phase B drives both
  // directions, phase C the frames one has more than the other. Classes 0 and
  // 3, where the planes agree, are left without voltage.
  memset(lut, 0, FI_PD_SSD_LUT_BYTES);
  lut[10] = (uint8_t)(0x20u | (white > black ? 0x08u : 0u));
  lut[20] = (uint8_t)(0x10u | (black > white ? 0x04u : 0u));
  lut[51] = both;
  lut[52] = (uint8_t)((black > white ? black : white) - both);
  lut[99] = 0x01;
  memset(&lut[100], cfg->u.ssd.frame_rate, 5);
}

static int prv_cmd1(const struct fi_pd_port *port, uint8_t cmd, uint8_t value) {
  return port->command(port->ctx, cmd, &value, 1);
}

static void prv_lock(const struct fi_pd_port *port) {
  if (port->lock) {
    port->lock(port->ctx);
  }
}

static void prv_unlock(const struct fi_pd_port *port) {
  if (port->unlock) {
    port->unlock(port->ctx);
  }
}

int fi_pd_panel_enter(struct fi_pd_panel *panel, const struct fi_pd_port *port) {
  int ret = 0;
  if (panel->cfg.family == FI_PD_UC81XX) {
    const struct fi_pd_uc81xx_config *uc = &panel->cfg.u.uc;
    // The stock partial-refresh order: CDI, CCSET and TSSET, power on, then
    // the power-off sequence and gate scan, which power on reloads.
    ret = port->command(port->ctx, UC_CDI, uc->cdi, uc->cdi_len);
    if (ret == 0)
      ret = prv_cmd1(port, UC_CCSET, uc->ccset);
    if (ret == 0)
      ret = prv_cmd1(port, UC_TSSET, uc->tsset);
    if (ret == 0 && uc->pwr_len != 0)
      ret = port->command(port->ctx, UC_PWR, uc->pwr, uc->pwr_len);
    if (ret == 0 && !panel->powered) {
      ret = port->command(port->ctx, UC_PON, NULL, 0);
      if (ret == 0)
        ret = port->wait(port->ctx, false);
      panel->powered = ret == 0;
    }
    if (ret == 0 && !uc->plain_enter)
      ret = prv_cmd1(port, UC_PFS, uc->pfs);
    if (ret == 0 && !uc->plain_enter)
      ret = prv_cmd1(port, UC_GATE_SCAN, uc->gate_scan);
  }
  // An SSD16xx is set up and powered by its first scan.
  panel->entered = ret == 0;
  return ret;
}

// Upload queued windows, up to `limit` bytes if a scan is waiting on them.
static int prv_upload(struct fi_pd *tb, const struct fi_pd_port *port, uint32_t limit) {
  uint32_t sent = 0;
  for (;;) {
    enum fi_pd_plane plane;
    struct fi_pd_window w;
    prv_lock(port);
    const bool more =
        (limit == 0 || sent < limit || !fi_pd_scan_needed(tb)) && fi_pd_next_write(tb, &plane, &w);
    prv_unlock(port);
    if (!more) {
      return 0;
    }
    const int ret = port->write_plane(port->ctx, plane, &w);
    if (ret != 0) {
      return ret;
    }
    sent += (uint32_t)(w.x1 - w.x0 + 1u) * (uint32_t)(w.y1 - w.y0 + 1u);
  }
}

static int prv_scan_uc(struct fi_pd_panel *panel, const struct fi_pd_port *port) {
  const struct fi_pd_uc81xx_config *uc = &panel->cfg.u.uc;
  int ret = port->scan_window ? port->scan_window(port->ctx, &panel->last_scan) : 0;
  // PSR after power on, before every refresh: power on reloads the panel's
  // own setting, which selects the built-in waveforms.
  if (ret == 0)
    ret = port->command(port->ctx, UC_PSR, uc->psr, sizeof(uc->psr));
  // The scan runs on its own clock; the panel's waveforms get theirs back at
  // once, whatever refreshes next.
  if (ret == 0 && uc->set_vdcs)
    ret = prv_cmd1(port, UC_VDCS, uc->vdcs);
  if (ret == 0 && uc->set_pll)
    ret = prv_cmd1(port, UC_PLL, uc->pll_scan);
  for (unsigned i = 0; i < 5 && ret == 0; i++) {
    uint8_t lut[FI_PD_UC_LUT_BYTES + FI_PD_UC_LUT_PAD_MAX] = {0};
    const bool padded =
        uc->lut_pad_mask != 0 ? ((uc->lut_pad_mask >> i) & 1u) != 0 : (i != 1 || uc->lut_pad_all);
    const uint8_t pad = (!padded || uc->lut_pad > FI_PD_UC_LUT_PAD_MAX) ? 0 : uc->lut_pad;
    fi_pd_panel_uc_lut(&panel->cfg, i, lut);
    ret = port->command(port->ctx, (uint8_t)(UC_LUT + i), lut, FI_PD_UC_LUT_BYTES + pad);
  }
  if (ret == 0)
    ret = port->command(port->ctx, UC_DRF, NULL, 0);
  if (ret == 0)
    ret = port->wait(port->ctx, true);
  if (uc->set_pll) {
    const int pll = prv_cmd1(port, UC_PLL, uc->pll_idle);
    if (ret == 0)
      ret = pll;
  }
  if (ret == 0)
    ret = port->command(port->ctx, UC_PTOUT, NULL, 0);
  return ret;
}

static int prv_scan_ssd(struct fi_pd_panel *panel, const struct fi_pd_port *port) {
  const struct fi_pd_ssd16xx_config *ssd = &panel->cfg.u.ssd;
  static const uint8_t ctrl1[2] = {0x00, 0x00}; // both planes as they are
  uint8_t lut[FI_PD_SSD_LUT_BYTES];
  int ret = port->command(port->ctx, SSD_CTRL1, ctrl1, ssd->ctrl1_len == 2 ? 2 : 1);
  if (ret == 0 && ssd->border != 0)
    ret = prv_cmd1(port, SSD_BORDER, ssd->border);
  // A waveform written to the register comes with its own voltages. It is
  // loaded for every scan: another refresh may have put the panel's back.
  fi_pd_panel_ssd_lut(&panel->cfg, lut);
  if (ret == 0)
    ret = port->command(port->ctx, SSD_LUT, lut, sizeof(lut));
  if (ret == 0)
    ret = prv_cmd1(port, SSD_GATE, ssd->gate);
  if (ret == 0)
    ret = port->command(port->ctx, SSD_SOURCE, ssd->source, sizeof(ssd->source));
  if (ret == 0)
    ret = prv_cmd1(port, SSD_VCOM, ssd->vcom);
  if (ret == 0)
    ret = prv_cmd1(port, SSD_CTRL2,
                   (uint8_t)(SSD_SEQ_SCAN | (panel->powered ? 0u : SSD_SEQ_POWER_ON)));
  if (ret == 0)
    ret = port->command(port->ctx, SSD_ACTIVATE, NULL, 0);
  if (ret == 0)
    ret = port->wait(port->ctx, true);
  panel->powered = panel->powered || ret == 0;
  return ret;
}

int fi_pd_panel_step(struct fi_pd_panel *panel, struct fi_pd *tb, const struct fi_pd_port *port,
                     bool *scanned) {
  const bool ssd = panel->cfg.family == FI_PD_SSD16XX;
  const bool rewrite = ssd || panel->cfg.u.uc.planes_volatile;
  *scanned = false;
  if (!panel->entered || !fi_pd_valid(tb)) {
    return -1;
  }
  int ret = prv_upload(tb, port, rewrite ? 0 : panel->cfg.upload_limit);
  if (ret != 0) {
    return ret;
  }

  prv_lock(port);
  const bool due = fi_pd_scan_needed(tb);
  if (due) {
    // A hold scan has nothing in flight and keeps the last scan's window.
    (void)fi_pd_scan_window(tb, &panel->last_scan);
  }
  prv_unlock(port);
  if (!due) {
    return 0;
  }

  ret = ssd ? prv_scan_ssd(panel, port) : prv_scan_uc(panel, port);
  if (ret != 0) {
    return ret;
  }

  prv_lock(port);
  fi_pd_scan_done(tb);
  if (rewrite) {
    // The controller may have copied NEW over OLD, or swapped them.
    fi_pd_refresh_planes(tb);
  }
  prv_unlock(port);
  panel->scans++;
  *scanned = true;
  return 0;
}

int fi_pd_panel_leave(struct fi_pd_panel *panel, struct fi_pd *tb, const struct fi_pd_port *port) {
  if (!panel->entered) {
    return 0;
  }
  panel->entered = false;
  int ret = 0;
  if (fi_pd_valid(tb)) {
    prv_lock(port);
    fi_pd_cancel(tb);
    if (panel->cfg.family == FI_PD_SSD16XX || panel->cfg.u.uc.planes_volatile) {
      fi_pd_refresh_planes(tb);
    }
    prv_unlock(port);
    ret = prv_upload(tb, port, 0);
  }
  const struct fi_pd_uc81xx_config *uc = &panel->cfg.u.uc;
  if (ret == 0 && panel->cfg.family == FI_PD_UC81XX && uc->cdi_idle_len != 0) {
    ret = port->command(port->ctx, UC_CDI, uc->cdi_idle, uc->cdi_idle_len);
  }
  return ret;
}
