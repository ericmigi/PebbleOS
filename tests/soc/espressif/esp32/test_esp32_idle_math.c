/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdint.h>

#include <clar.h>
#include <esp32_idle_math.h>

void test_esp32_idle_math__cal_to_period(void) {
  // 150 kHz slow clock over 512 cycles: ~136533 XTAL cycles at 40 MHz.
  const uint32_t period = esp32_idle_cal_to_period(136533U, 512U);
  cl_assert(period > 0U);
  // 500 kHz / 150 kHz = 3.3333 LACT ticks/slow cycle -> ~218453 in 16.16 fixed point.
  cl_assert(period >= 218400U && period <= 218500U);

  // Reject out-of-range calibration values (0, >400 kHz, <40 kHz).
  cl_assert_equal_i(esp32_idle_cal_to_period(0U, 512U), 0U);
  cl_assert_equal_i(esp32_idle_cal_to_period(136533U, 0U), 0U);
  cl_assert_equal_i(esp32_idle_cal_to_period(512U * 99U, 512U), 0U);
  cl_assert_equal_i(esp32_idle_cal_to_period(512U * 1001U, 512U), 0U);

  // Exact boundary values: 400 kHz (100 XTAL/slow) and 40 kHz (1000 XTAL/slow).
  cl_assert_equal_i(esp32_idle_cal_to_period(512U * 100U, 512U), (5U << 16) / 4U);
  cl_assert_equal_i(esp32_idle_cal_to_period(512U * 1000U, 512U), (25U << 16) / 2U);
}

void test_esp32_idle_math__round_trip_and_wrap(void) {
  const uint32_t period = esp32_idle_cal_to_period(136533U, 512U);
  const uint64_t sleep_us = 10000000ULL; // 10 s
  const uint64_t expected_lact = sleep_us / ESP32_IDLE_LACT_US_TICK;

  const uint64_t rtc_ticks = esp32_idle_us_to_rtc(sleep_us, period);
  const uint64_t back_lact = esp32_idle_rtc_to_lact(0U, rtc_ticks, period);
  cl_assert(back_lact <= expected_lact);
  cl_assert(expected_lact - back_lact <= (period >> 16) + 2U);

  // 48-bit RTC counter wraparound.
  const uint64_t start = ESP32_IDLE_RTC_MASK - 37U;
  const uint64_t end = (start + rtc_ticks) & ESP32_IDLE_RTC_MASK;
  cl_assert_equal_i(esp32_idle_rtc_to_lact(start, end, period), back_lact);

  // Uncalibrated period returns 0.
  cl_assert_equal_i(esp32_idle_us_to_rtc(sleep_us, 0U), 0U);
}

void test_esp32_idle_math__sleep_window(void) {
  const uint64_t now = 10000000ULL;
  const uint32_t min_us = 10000U;
  const uint32_t max_us = 10000000U;
  const uint32_t overhead = 1800U;

  // Bounded by tighter of OS alarm and BT pre-wake.
  cl_assert_equal_i(
      esp32_idle_sleep_window_us(now, now + 5000000ULL, now + 950000ULL, min_us, max_us, overhead),
      950000U - overhead);
  cl_assert_equal_i(
      esp32_idle_sleep_window_us(now, now + 200000ULL, now + 950000ULL, min_us, max_us, overhead),
      200000U - overhead);

  // Unarmed alarm + no BT wake -> capped at max - overhead.
  cl_assert_equal_i(
      esp32_idle_sleep_window_us(now, UINT64_MAX, UINT64_MAX, min_us, max_us, overhead),
      max_us - overhead);

  // Far deadline capped at max_us.
  cl_assert_equal_i(
      esp32_idle_sleep_window_us(now, now + 60000000ULL, UINT64_MAX, min_us, max_us, overhead),
      max_us);

  // Past or too-short deadlines return 0.
  cl_assert_equal_i(esp32_idle_sleep_window_us(now, now, UINT64_MAX, min_us, max_us, overhead), 0U);
  cl_assert_equal_i(esp32_idle_sleep_window_us(now, now - 5U, UINT64_MAX, min_us, max_us, overhead),
                    0U);
  cl_assert_equal_i(
      esp32_idle_sleep_window_us(now, now + min_us - 1U, UINT64_MAX, min_us, max_us, overhead), 0U);
  cl_assert_equal_i(
      esp32_idle_sleep_window_us(now, now + min_us, UINT64_MAX, min_us, max_us, overhead),
      min_us - overhead);
}
