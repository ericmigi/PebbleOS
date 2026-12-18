/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <clar.h>
#include <sleep_window.h>

#define NOW    (60ULL * ESP32C3_SYSTIMER_HZ)
#define PERIOD (100U << 16)
#define FAR    (NOW + ESP32C3_SYSTIMER_HZ)

void test_esp32s3_sleep_window__unsafe_windows(void) {
  cl_assert(!esp32s3_sleep_window(NOW - 1, FAR, FAR, PERIOD, false, false));
  cl_assert(!esp32s3_sleep_window(NOW, FAR, FAR, PERIOD, true, false));
  cl_assert(!esp32s3_sleep_window(NOW, FAR, FAR, PERIOD, false, true));
  cl_assert(!esp32s3_sleep_window(NOW, FAR, FAR, 0, false, false));
  cl_assert(!esp32s3_sleep_window(NOW, FAR, 0, PERIOD, false, false));
  cl_assert(!esp32s3_sleep_window(NOW, NOW, FAR, PERIOD, false, false));
  cl_assert(!esp32s3_sleep_window(NOW, FAR, NOW - 1, PERIOD, false, false));
  cl_assert(!esp32s3_sleep_window(NOW, FAR, NOW + 5 * S3_TICKS_MS, PERIOD, false, false));
}

void test_esp32s3_sleep_window__earlier_deadline_and_cap(void) {
  for (unsigned ms = 6; ms <= 500; ms++) {
    const uint64_t due = NOW + ms * S3_TICKS_MS;
    uint32_t ticks = esp32s3_sleep_window(NOW, FAR, due, PERIOD, false, false);
    cl_assert_equal_i(ticks, esp32s3_sleep_window(NOW, due, FAR, PERIOD, false, false));
    cl_assert_equal_i(ticks, ((ms < 200 ? ms : 200) * 152U) - 320U);
  }
}

void test_esp32s3_sleep_window__drift_and_wrap(void) {
  const uint64_t start = ESP32C3_IDLE_RTC_MASK - 10;
  for (unsigned ratio = 40; ratio <= 400; ratio++) {
    const unsigned period = ratio << 16;
    const unsigned ticks = esp32s3_sleep_window(NOW, UINT64_MAX, FAR, period, false, false);
    const uint64_t end = (start + ticks) & ESP32C3_IDLE_RTC_MASK;
    const uint64_t elapsed = esp32c3_idle_rtc_to_ticks(start, end, period);
    cl_assert(elapsed > 187U * S3_TICKS_MS);
    cl_assert(elapsed * 105 / 100 + 2U * S3_TICKS_MS < 200U * S3_TICKS_MS);
  }
}

void test_esp32s3_sleep_window__recover_from_link_loss(void) {
  struct esp32s3_sleep_retry retry = {0};
  uint64_t now = NOW;
  for (unsigned i = 0; i < 4; i++) {
    esp32s3_sleep_backoff(&retry, now);
    cl_assert_equal_i(retry.delay_s, i == 0 ? 30 : i == 1 ? 60 : 120);
    cl_assert(esp32s3_sleep_limit(&retry, now, UINT64_MAX) == now);
    now = retry.resume;
    cl_assert(esp32s3_sleep_limit(&retry, now, UINT64_MAX) == now + 50U * S3_TICKS_MS);
    cl_assert(esp32s3_sleep_limit(&retry, now, now + 1) == now + 1);
  }
  now = retry.cautious_until;
  cl_assert(esp32s3_sleep_limit(&retry, now, UINT64_MAX) == UINT64_MAX);
  esp32s3_sleep_backoff(&retry, now);
  cl_assert_equal_i(retry.delay_s, 30);
}
