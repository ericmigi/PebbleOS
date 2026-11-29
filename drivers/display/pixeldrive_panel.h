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

#pragma once

// PixelDrive: the scans, per controller family.
//
// Runs the scans the planner (pixeldrive.h) asks for. A scan is one refresh
// with a waveform of a frame or two loaded into the controller, in which the
// two RAM planes of a pixel mean:
//
//   OLD = NEW      hold: no voltage
//   OLD 0, NEW 1   drive towards white
//   OLD 1, NEW 0   drive towards black
//
// The controller stays powered between scans. Two families are covered, and a
// panel is a configuration of one of them:
//
//   UltraChip UC81xx (UC8179, UC8279): waveform registers 0x20-0x24, planes
//     DTM1/DTM2, a partial window that limits the scan to the pixels on
//     their way.
//   Solomon SSD16xx (SSD1677): waveform register 0x32, planes RED/BW RAM.
//     Every scan covers the panel, and the controller may copy or swap the
//     planes when it ends, so both are written again for the tiles in flight.
//
// What differs between two boards with one controller — rotation, mirroring,
// hidden gates, bus — stays with the host, behind a port of four functions.
// Plain C, no allocation.
//
// EXPERIMENTAL DRIVE. Short custom waveforms repeated at a high rate are not
// what the panel maker characterised: they may cause image retention or wear
// the panel, and long-term life has not been validated. Let a stock waveform
// settle the image once motion stops.

#include "pixeldrive.h"

#ifdef __cplusplus
extern "C" {
#endif

struct fi_pd_port {
  void *ctx;
  // Send a command and its data. 0, or a negative errno.
  int (*command)(void *ctx, uint8_t cmd, const uint8_t *data, size_t len);
  // Address planner window `window` of `plane` in the controller's RAM and
  // send its bytes, read with fi_pd_read(), in the controller's order.
  int (*write_plane)(void *ctx, enum fi_pd_plane plane, const struct fi_pd_window *window);
  // Limit the coming scan to the area a planner window covers. NULL for a
  // controller that scans the whole panel.
  int (*scan_window)(void *ctx, const struct fi_pd_window *window);
  // Wait for BUSY after a power command (refresh false) or for a scan to
  // start and end (refresh true).
  int (*wait)(void *ctx, bool refresh);
  // Optional: serialize the planner against another thread's fi_pd_note().
  void (*lock)(void *ctx);
  void (*unlock)(void *ctx);
};

enum fi_pd_family {
  FI_PD_UC81XX,
  FI_PD_SSD16XX
};

// How a UC81xx part lays a waveform group out.
enum fi_pd_uc_lut {
  // UC8179: rails of the four phases in one byte, their frame counts, a repeat
  // count. 42 bytes a table.
  FI_PD_UC_LUT_RAILS_FIRST,
  // UC8279 (X4 Pro): a count, four phases of rail and frames in a byte each,
  // two counts. 42 bytes a table.
  FI_PD_UC_LUT_RAIL_PER_PHASE,
};

struct fi_pd_uc81xx_config {
  enum fi_pd_uc_lut lut;
  uint8_t psr[2];      // PSR with REG set: the register waveform
  uint8_t cdi[2];      // CDI (0x50) of a partial refresh
  uint8_t cdi_len;     // 1 or 2
  uint8_t cdi_idle[2]; // CDI restored on leaving, if cdi_idle_len is not 0
  uint8_t cdi_idle_len;
  uint8_t ccset;     // CCSET (0xE0)
  uint8_t tsset;     // TSSET (0xE5) of a partial refresh
  uint8_t pfs;       // PFS (0x03)
  uint8_t gate_scan; // gate scan (0xE1)
  // Zero bytes sent after every table but WW: the UC8179's other tables hold
  // ten phases, not seven, and phases left unwritten keep running what they
  // last held.
  uint8_t lut_pad;
  // The WW table is padded as well: the UC8279's five tables are all seven phases of seven bytes.
  bool lut_pad_all;
  // If not 0, the tables that are padded, bit i for table i, instead of the
  // rules above: a UC8253's VCOM and KW tables hold eight groups, the others six.
  uint8_t lut_pad_mask;
  // The controller may copy NEW over OLD, or have the two trade places, when
  // a scan ends: both planes of the tiles in flight are written again before
  // the next, as on an SSD16xx. A host whose controller trades them follows
  // that in write_plane(), from the scans its wait() has seen end.
  bool planes_volatile;
  // Leave the power-off sequence (0x03) and gate scan (0xE1) as they are.
  bool plain_enter;
  // With its waveforms in registers a UC81xx takes its voltages from
  // registers too, not from the panel's calibration. VCOM (0x82) is the one
  // that makes a held pixel see no voltage: left unset, every scan pushes the
  // held pixels a little and the scanned area drifts to grey. Sent before
  // every scan if set_vdcs; the power setting (0x01) when PixelDrive starts,
  // if pwr_len is not 0.
  bool set_vdcs;
  uint8_t vdcs;
  uint8_t pwr[5];
  uint8_t pwr_len;
  // PLL (0x30) of a scan, and the value put back after each, for the panel's
  // own waveforms; both ignored unless set_pll.
  bool set_pll;
  uint8_t pll_scan;
  uint8_t pll_idle;
};

struct fi_pd_ssd16xx_config {
  uint8_t frame_rate; // frame rate code of the waveform's groups
  uint8_t gate;       // gate voltage (0x03)
  uint8_t source[3];  // VSH1, VSH2, VSL (0x04)
  uint8_t vcom;       // VCOM (0x2C)
  uint8_t border;     // border waveform (0x3C) of a scan, 0 to leave it
  uint8_t ctrl1_len;  // data bytes of display update control 1 (0x21): 1 or 2
};

struct fi_pd_panel_config {
  enum fi_pd_family family;
  // Frames a scan drives a pixel towards black and towards white, 1..63.
  uint8_t frames_black;
  uint8_t frames_white;
  // Plane bytes to upload before a scan goes ahead with what it has, so a
  // large change does not stall the pixels already on their way. 0 for no
  // limit. Ignored on SSD16xx, whose planes have to be whole before a scan.
  uint32_t upload_limit;
  union {
    struct fi_pd_uc81xx_config uc;
    struct fi_pd_ssd16xx_config ssd;
  } u;
};

struct fi_pd_panel {
  struct fi_pd_panel_config cfg;
  bool entered;
  // The controller's clock and analog supply are on. Set it before
  // fi_pd_panel_enter() to what the host knows; read it back afterwards.
  bool powered;
  struct fi_pd_window last_scan;
  uint32_t scans;
};

// The values of the Xteink X4 Pro's UC8279, of its UC8179 batch, and of the
// Xteink X4's SSD1677 (GDEQ0426T82), with two frames a scan in each direction.
void fi_pd_panel_uc8279_x4(struct fi_pd_panel_config *cfg);
void fi_pd_panel_uc8179_x4(struct fi_pd_panel_config *cfg);
void fi_pd_panel_ssd1677_x4(struct fi_pd_panel_config *cfg);
// The LilyGO T-Deck Pro's UC8253 (GDEQ031T10, 240 x 320). Not run on a
// panel: the voltages, clock and timings are from another driver's readings
// of one.
void fi_pd_panel_uc8253_gdeq031t10(struct fi_pd_panel_config *cfg);

#define FI_PD_UC_LUT_BYTES   42u
#define FI_PD_UC_LUT_PAD_MAX 18u
#define FI_PD_SSD_LUT_BYTES  105u
// A scan's waveform: table `index` of a UC81xx (register 0x20 + index: VCOM,
// WW, KW, WK, KK), FI_PD_UC_LUT_BYTES; or the whole table of an SSD16xx
// (register 0x32), FI_PD_SSD_LUT_BYTES.
void fi_pd_panel_uc_lut(const struct fi_pd_panel_config *cfg, unsigned index, uint8_t *lut);
void fi_pd_panel_ssd_lut(const struct fi_pd_panel_config *cfg, uint8_t *lut);

// Set the controller up for scans. Both planes must hold the image shown.
int fi_pd_panel_enter(struct fi_pd_panel *panel, const struct fi_pd_port *port);

// Upload what the planner has queued and, if pixels are on their way, run one
// scan. `scanned` reports whether one ran. On an error the controller and the
// planner no longer agree: invalidate the planner and refresh another way.
int fi_pd_panel_step(struct fi_pd_panel *panel, struct fi_pd *tb, const struct fi_pd_port *port,
                     bool *scanned);

// Leave: hold the pixels still on their way where they are and bring both
// planes to the target. The controller stays powered. Call
// fi_pd_panel_step() until fi_pd_idle() first to let them finish.
int fi_pd_panel_leave(struct fi_pd_panel *panel, struct fi_pd *tb, const struct fi_pd_port *port);

#ifdef __cplusplus
}
#endif
