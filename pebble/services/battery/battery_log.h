/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

//! Record a battery sample in the discharge log, once a minute and on USB changes.
void battery_log_sample(uint16_t millivolts, uint8_t percent, bool usb);

#if UNITTEST
void battery_log_reset_for_tests(void);
#endif

//! Copy the active bank's newest whole records. Zero requests a full download.
size_t battery_log_recent(uint8_t *out, size_t capacity);
