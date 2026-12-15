/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

#define ESP32_IDLE_XTAL_HZ       40000000U
#define ESP32_IDLE_LACT_HZ       500000U
#define ESP32_IDLE_LACT_US_TICK  2U
#define ESP32_IDLE_RTC_MASK      ((1ULL << 48) - 1U)
#define ESP32_IDLE_XTAL_LACT_DIV (ESP32_IDLE_XTAL_HZ / ESP32_IDLE_LACT_HZ)

// LACT (500 kHz) ticks per RTC slow clock cycle in 16.16 fixed point; 0 if out of 40..400 kHz.
static inline uint32_t esp32_idle_cal_to_period(uint32_t xtal_cycles, uint32_t cal_cycles) {
  if (cal_cycles == 0U || (uint64_t)xtal_cycles < (uint64_t)cal_cycles * 100U ||
      (uint64_t)xtal_cycles > (uint64_t)cal_cycles * 1000U) {
    return 0U;
  }

  return (uint32_t)(((uint64_t)xtal_cycles << 16) /
                    ((uint64_t)ESP32_IDLE_XTAL_LACT_DIV * cal_cycles));
}

// Convert a microsecond sleep duration into RTC slow clock ticks.
static inline uint64_t esp32_idle_us_to_rtc(uint64_t us, uint32_t slow_period) {
  if (slow_period == 0U) {
    return 0U;
  }

  const uint64_t lact_ticks = us / ESP32_IDLE_LACT_US_TICK;
  if (lact_ticks > (UINT64_MAX >> 16)) {
    return ((lact_ticks / slow_period) << 16) + (((lact_ticks % slow_period) << 16) / slow_period);
  }
  return (lact_ticks << 16) / slow_period;
}

// Convert elapsed 48-bit RTC slow clock ticks back into LACT (500 kHz) ticks.
static inline uint64_t esp32_idle_rtc_to_lact(uint64_t rtc_start, uint64_t rtc_end,
                                              uint32_t slow_period) {
  const uint64_t elapsed = (rtc_end - rtc_start) & ESP32_IDLE_RTC_MASK;

  return (elapsed * slow_period) >> 16;
}

// Compute usable light-sleep duration (us) bounded by OS alarm, BT pre-wake, min/max, and overhead.
static inline uint32_t esp32_idle_sleep_window_us(uint64_t now_us, uint64_t alarm_us,
                                                  uint64_t bt_wake_us, uint32_t min_us,
                                                  uint32_t max_us, uint32_t overhead_us) {
  const uint64_t deadline = (alarm_us < bt_wake_us) ? alarm_us : bt_wake_us;

  if (deadline == UINT64_MAX) {
    return (max_us > overhead_us) ? (max_us - overhead_us) : 0U;
  }
  if (deadline <= now_us) {
    return 0U;
  }

  const uint64_t delta = deadline - now_us;
  if (delta < min_us || delta <= overhead_us) {
    return 0U;
  }

  const uint64_t sleep_us = delta - overhead_us;
  return (sleep_us > max_us) ? max_us : (uint32_t)sleep_us;
}
