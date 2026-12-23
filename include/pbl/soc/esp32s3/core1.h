/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pbl/kernel/compiler.h>

// The second core, outside the kernel: one function that never returns, in internal RAM, with
// interrupts off. It must not call the kernel, and shares only single-writer words with core 0.

/** Start @p entry on core 1. Call once, before anything uses the RAM of the ROM's core 1 stack. */
void esp32s3_core1_start(void (*entry)(void), void *stack, size_t size);

/** Stop or restart its clock where it stands. While it runs, idle keeps the CPU clock at full speed. */
void esp32s3_core1_clock(bool on);
extern volatile bool esp32s3_core1_on;

/** Hold core 1 at its next checkpoint while the caches are off. Interrupts are masked, not nested. */
void esp32s3_core1_pause(void);
void esp32s3_core1_resume(void);

extern volatile uint32_t esp32s3_core1_asked, esp32s3_core1_answered, esp32s3_core1_done;

/** Core 1 calls this wherever it can wait for a flash write. */
static PBL_ALWAYS_INLINE void esp32s3_core1_checkpoint(void) {
  const uint32_t asked = esp32s3_core1_asked;
  if (asked != esp32s3_core1_done) {
    __asm__ volatile("memw" ::: "memory");
    esp32s3_core1_answered = asked;
    while (esp32s3_core1_done != asked) {
    }
  }
}
