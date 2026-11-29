/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "uc8279_x4.h"

/*
 * Watchface animation on the X4 Pro's UltraChip panels with PixelDrive: each pixel a
 * frame changes is driven for a few short scans of its own while the others are held, instead of
 * one waveform per frame. The compositor reports the pixels a frame changes; the panel thread
 * uploads their tiles and scans for as long as any is in flight.
 *
 * The planner and the scan sequences are pixeldrive.h and pixeldrive_panel.h; this is their port
 * to the driver's transport, rotation and locking.
 */

#ifdef CONFIG_DISPLAY_UC8279_PIXELDRIVE

void uc8279_pixeldrive_init(const struct pbl_display_ssd1677 *epd);

// Whether watchface frames are animated at all.
bool uc8279_pixeldrive_enabled(void);

// From the compositor's task.
bool uc8279_pixeldrive_diff_begin(const struct pbl_display_ssd1677 *epd);
void uc8279_pixeldrive_diff_row(const struct pbl_display_ssd1677 *epd, uint16_t y, uint16_t x,
                                const uint8_t *changed, size_t len);
void uc8279_pixeldrive_diff_end(const struct pbl_display_ssd1677 *epd);
// Take a frame whose changes were all reported. False leaves it to the stock waveforms.
bool uc8279_pixeldrive_submit(const struct pbl_display_ssd1677 *epd,
                              const struct pbl_display_buffer *buf);
// Whether PixelDrive answers for the idle cleanup, and the delay until it: 0 for none due.
// With arm, the next update without changes runs it.
bool uc8279_pixeldrive_settle(const struct pbl_display_ssd1677 *epd, bool arm, uint32_t *delay);

// From the panel thread, holding the display lock.
bool uc8279_pixeldrive_busy(const struct pbl_display_ssd1677 *epd);
// Upload what changed and scan once. An error leaves the planes unknown.
int uc8279_pixeldrive_step(const struct pbl_display_ssd1677 *epd);
// Let the pixels in flight land, before another refresh uses the panel. They land from the
// framebuffer: if it is no longer the frame they were reported for, the next refresh is a clean
// one instead.
int uc8279_pixeldrive_finish(const struct pbl_display_ssd1677 *epd, bool frame_intact);
// A stock refresh of buf ended: with ok, both planes hold it and the panel shows it.
void uc8279_pixeldrive_synced(const struct pbl_display_ssd1677 *epd,
                              const struct pbl_display_buffer *buf, bool ok);
// The framebuffer of the last frame, or nullptr.
const uint8_t *uc8279_pixeldrive_frame(void);

#else

static inline void uc8279_pixeldrive_init(const struct pbl_display_ssd1677 *epd) {
}
static inline bool uc8279_pixeldrive_busy(const struct pbl_display_ssd1677 *epd) {
  return false;
}
static inline int uc8279_pixeldrive_step(const struct pbl_display_ssd1677 *epd) {
  return 0;
}
static inline int uc8279_pixeldrive_finish(const struct pbl_display_ssd1677 *epd,
                                           bool frame_intact) {
  return 0;
}
static inline void uc8279_pixeldrive_synced(const struct pbl_display_ssd1677 *epd,
                                            const struct pbl_display_buffer *buf, bool ok) {
}
static inline const uint8_t *uc8279_pixeldrive_frame(void) {
  return nullptr;
}

#endif
