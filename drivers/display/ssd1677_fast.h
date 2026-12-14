/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <pbl/drivers/display/ssd1677.h>

/*
 * Unified epd_fast backend for 480x800 quarter-turned SSD1677 and UC8279/UC8179
 * panels with PSRAM (Boox Picco, Xteink X4 Pro, native_xteinkx4pro sim).
 */
int ssd1677_fast_init(const struct pbl_display_ssd1677 *epd);
bool ssd1677_fast_enabled(void);
/* Returns 0 if disabled, 1 if caller should complete synchronously, 2 if completing async. */
int ssd1677_fast_submit(const struct pbl_display_ssd1677 *epd, const struct pbl_display_buffer *buf,
                        uint16_t y0, uint16_t y1);
void ssd1677_fast_invalidate(void);
void ssd1677_fast_drain(uint32_t timeout_ms);
void ssd1677_fast_request_clean(void);

/* Low-level transport hooks provided by ssd1677.c. */
int ssd1677_low_cmd(const struct pbl_display_ssd1677 *epd, uint8_t cmd, const uint8_t *data,
                    size_t len);
int ssd1677_low_ram_window(const struct pbl_display_ssd1677 *epd,
                           const struct pbl_display_ssd1677_window *w);
int ssd1677_low_wait_busy(const struct pbl_display_ssd1677 *epd);
