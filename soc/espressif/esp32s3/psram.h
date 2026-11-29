/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

// Find the octal PSRAM on the memory bus, map it and test it. The board runs without it when
// any step fails.
void esp32s3_psram_init(uint32_t cpu_hz);
