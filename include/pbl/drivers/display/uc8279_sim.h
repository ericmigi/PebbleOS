/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pbl/drivers/display.h>

/**
 * @defgroup drivers_display_uc8279_sim Simulated UC8279 panel
 * @ingroup drivers_display
 * @brief The Xteink X4 Pro's panel on a native build: the @ref drivers_display_ssd1677 driver on
 * a model of the UC8279 and of its ink, shown in an SDL window.
 *
 * The driver runs as on the reader, writing the same commands and planes to an SPI bus and
 * waiting on the same BUSY line. Behind them a model keeps the controller's two RAM planes, its
 * partial window and waveform registers, and how far each pixel's ink has moved: a refresh drives
 * the pixels of its window as the loaded waveform says, for as long as the waveform lasts. The
 * window shows the ink, in four tones, as the panel is mounted.
 *
 * The model counts what a real controller would not forgive: bytes sent while BUSY, a register
 * waveform refresh without its tables, a partial refresh without a window. @c epdsim prints them.
 * @{
 */

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_display pbl_display_uc8279_sim;
/** @endcond */

/** @brief The simulated panel's display. */
#define UC8279_SIM_DISPLAY (&pbl_display_uc8279_sim)

/** @} */
