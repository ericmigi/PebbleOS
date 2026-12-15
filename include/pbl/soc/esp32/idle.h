/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

/** @brief Idle states for original ESP32, see pbl_idle_state_block(). */
enum soc_esp32_idle_state {
  SOC_ESP32_IDLE_WFI = 0,
  SOC_ESP32_IDLE_XTAL_2M = 1,
#ifdef CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP
  SOC_ESP32_IDLE_LIGHT_SLEEP = 2,
#endif
};

/** @brief Record whether the BT controller is enabled (requires 40 MHz XTAL kept on in sleep). */
void esp32_idle_bt_set_enabled(bool enabled);

/** @brief Record the controller's upcoming modem-sleep window so idle pre-wakes BBPLL in time. */
void esp32_idle_bt_set_sleep_us(uint32_t sleep_us);

/** @brief Clear any pending controller pre-wake deadline once the controller wakes or disables. */
void esp32_idle_bt_clear_sleep(void);
