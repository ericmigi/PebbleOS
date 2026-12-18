/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/display/ssd1677.h>

// Shared by grey plane transfers and cursor encoding while holding the display lock.
#define UC8279_TRANSFER_BYTES 6400U
uint8_t *uc8279_x4_transfer_tile(void);

int uc8279_x4_leave_grey(const struct pbl_display_ssd1677 *epd,
                         const struct pbl_display_buffer *buf);
enum uc8279_grey_action {
  UC8279_GREY_SKIP,
  UC8279_GREY_DRAW,
  UC8279_GREY_CLEAR
};

int uc8279_x4_prepare_grey(const struct pbl_display_ssd1677 *epd,
                           const struct pbl_display_buffer *buf, enum uc8279_grey_action *action);
int uc8279_x4_finish_grey(const struct pbl_display_ssd1677 *epd,
                          const struct pbl_display_buffer *buf);
int uc8279_x4_probe(const struct pbl_display_ssd1677 *epd);
int uc8279_x4_init(const struct pbl_display_ssd1677 *epd);
int uc8279_x4_power_off(const struct pbl_display_ssd1677 *epd);
void uc8279_x4_submit(const struct pbl_display_ssd1677 *epd, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1);

// Wait for the panel or a replacement frame. The caller rechecks both conditions.
void uc8279_x4_wait_event(void *ctx, struct pbl_sem *wake);
int uc8279_x4_wait_ready(const struct pbl_display_ssd1677 *epd);
// Wait for BUSY_N to return high.
int uc8279_x4_wait(const struct pbl_display_ssd1677 *epd);
// CRC of a tile of the framebuffer, as the dirty-tile checksums hold it.
uint32_t uc8279_x4_tile_crc(const uint8_t *data, unsigned pitch, unsigned bytes, unsigned rows);
// The controller window showing framebuffer pixels left..right of rows top..bottom.
struct pbl_display_ssd1677_window uc8279_x4_scan_rect(const struct pbl_display_ssd1677 *epd,
                                                      unsigned left, unsigned top, unsigned right,
                                                      unsigned bottom);
// Enter partial mode on a controller window.
int uc8279_x4_partial_window(const struct pbl_display_ssd1677 *epd,
                             const struct pbl_display_ssd1677_window *w);

// Shared SPI transport and framebuffer-to-panel rotation. A null frame fills the plane white.
int epaper_write_command(const struct pbl_display_ssd1677 *epd, uint8_t command,
                         const uint8_t *data, size_t len);
int epaper_write_frame(const struct pbl_display_ssd1677 *epd, uint8_t command,
                       const uint8_t *frame);

// Write an address-windowed UC8279 plane, excluding the hidden gate lines.
int epaper_write_window(const struct pbl_display_ssd1677 *epd, uint8_t command,
                        const uint8_t *frame, const struct pbl_display_ssd1677_window *window,
                        bool invert);
