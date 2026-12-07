/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>

void esp32_clock_enable_pll(bool update_timer);
void esp32_idle_wake_80mhz(void);
void esp32_idle_note_uart_rx(void);
