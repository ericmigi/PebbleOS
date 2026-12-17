/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

enum soc_esp32s3_idle_state {
  SOC_ESP32S3_IDLE_WFI,
  SOC_ESP32S3_IDLE_XTAL,
};

void esp32s3_idle_restore_apb(void);
