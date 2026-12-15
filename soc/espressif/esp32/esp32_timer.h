/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <pbl/kernel/compiler.h>
#include <pbl/kernel/mmio.h>
#include <pbl/util/bits.h>

#define ESP32_LACT_CONFIG_REG (0x3ff5f000U + 0x70U)
#define ESP32_LACT_DIV_MASK   PBL_GENMASK(28, 13)
// 500 kHz (2 us/tick) keeps LACT_DIVIDER >= 4 down to 2 MHz APB (divider 2 misses alarms on ESP32).
#define ESP32_LACT_HZ          500000U
#define ESP32_LACT_US_PER_TICK 2U

static PBL_ALWAYS_INLINE uint32_t esp32_timer_prep_apb_cfg(uint32_t apb_mhz) {
  return (pbl_readl(ESP32_LACT_CONFIG_REG) & ~ESP32_LACT_DIV_MASK) |
         PBL_FIELD_PREP(ESP32_LACT_DIV_MASK, apb_mhz * ESP32_LACT_US_PER_TICK);
}

uint64_t esp32_timer_now_us(void);
uint64_t esp32_timer_alarm_get_us(void);
bool esp32_timer_alarm_set_us(uint64_t target_us);
uint64_t esp32_timer_suspend_ticks(void);
void esp32_timer_resume_ticks(uint64_t ticks, uint32_t apb_mhz);
