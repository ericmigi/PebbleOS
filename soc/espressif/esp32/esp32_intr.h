/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

typedef void (*esp32_cpu_isr_t)(void *arg);

esp32_cpu_isr_t esp32_cpu_intr_set(int intr_num, esp32_cpu_isr_t fn, void *arg);
void esp32_cpu_intr_enable(uint32_t mask);
void esp32_cpu_intr_trigger(int intr_num);
