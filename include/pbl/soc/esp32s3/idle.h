/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

enum soc_esp32s3_idle_state {
  SOC_ESP32S3_IDLE_WFI,
  SOC_ESP32S3_IDLE_RADIO_SLEEP,
  SOC_ESP32S3_IDLE_XTAL = SOC_ESP32S3_IDLE_RADIO_SLEEP,
};

void esp32s3_idle_restore_apb(void);

#ifdef CONFIG_SOC_ESP32S3_LIGHT_SLEEP
void esp32s3_sleep_set_radio_window(uint32_t duration_us);
void esp32s3_sleep_init(void);
void esp32s3_sleep_link(uint16_t interval, uint16_t latency, uint8_t reason);
void esp32s3_sleep_frontlight(bool on);
struct esp32s3_sleep_stats {
  uint64_t ticks;
  uint32_t wakes, rejects, faults;
  uint32_t disconnects, timeouts, last_reason, last_drop_ms, retries;
  uint32_t late, stalled, interval, latency, reset_cause, flags, wait_ms;
  uint32_t radio_windows, max_sleep_us;
};
struct esp32s3_sleep_stats esp32s3_sleep_stats(void);
#endif
