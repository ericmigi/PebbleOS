/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

// The ESP32-S3 shares the C3's 16 MHz timer and 48-bit RTC counter.
#include "../esp32c3/idle_gate.h"

#define S3_TICKS_MS (ESP32C3_SYSTIMER_HZ / 1000U)

struct esp32s3_sleep_retry {
  uint64_t resume, cautious_until;
  uint32_t delay_s;
};

// Supervision loss can come from the phone going out of range. It is not a hardware fault.
static inline void esp32s3_sleep_backoff(struct esp32s3_sleep_retry *retry, uint64_t now) {
  uint32_t delay = now >= retry->cautious_until ? 30U : retry->delay_s * 2U;
  retry->delay_s = delay > 120U ? 120U : delay;
  retry->resume = now + (uint64_t)retry->delay_s * ESP32C3_SYSTIMER_HZ;
  retry->cautious_until = retry->resume + 300ULL * ESP32C3_SYSTIMER_HZ;
}

static inline uint64_t esp32s3_sleep_limit(const struct esp32s3_sleep_retry *retry,
                                           uint64_t now, uint64_t kernel) {
  if (now < retry->resume) {
    return now;
  }
  const uint64_t limit = now + 50U * S3_TICKS_MS;
  return now < retry->cautious_until && kernel > limit ? limit : kernel;
}

// Prefer a missed sleep to a late connection event. The controller supplies an
// absolute deadline for each modem sleep and the kernel may need to wake sooner.
static inline uint32_t esp32s3_sleep_window(uint64_t now, uint64_t kernel, uint64_t radio,
                                            uint32_t period, bool usb, bool wdt) {
  const uint64_t deadline = kernel < radio ? kernel : radio;
  if (now < 60ULL * ESP32C3_SYSTIMER_HZ ||
      esp32c3_idle_blockers(now, deadline, usb, wdt, period != 0U)) {
    return 0;
  }
  const uint64_t remaining = deadline - now;
  const uint32_t cap = 200U * S3_TICKS_MS;
  const uint32_t span = remaining < cap ? (uint32_t)remaining : cap;
  const uint32_t margin = 2U * S3_TICKS_MS + span / 20U;
  if (span < margin + 3U * S3_TICKS_MS) {
    return 0;
  }
  return esp32c3_idle_ticks_to_rtc(span - margin, period);
}
