/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/soc/esp32s3/core1.h>

#include <pbl/kernel/mmio.h>
#include <pbl/util/bits.h>

#include <devicetree/regs.h>

#define CORE_1_CONTROL_0 (PBL_DT_REG_SYSTEM + 0x0U)
#define CORE_1_RUNSTALL  PBL_BIT(0)
#define CORE_1_CLOCK     PBL_BIT(1)
#define CORE_1_RESET     PBL_BIT(2)
#define ROM_SET_APPCPU_BOOT_ADDR ((void (*)(uint32_t))0x40000720U)

volatile bool esp32s3_core1_on;
volatile uint32_t esp32s3_core1_asked, esp32s3_core1_answered, esp32s3_core1_done;

// Read by the entry stub
void (*esp32s3_core1_entry)(void);
void *esp32s3_core1_stack;

// From the ROM, on its stack: take ours and the kernel's window handlers.
__asm__(".section .ramfunc.text.core1, \"ax\"\n"
        "  .align 4\n"
        "  .literal_position\n"
        "esp32s3_core1_boot:\n"
        "  movi a2, 0x00040023\n"  // windowed calls, interrupts masked
        "  wsr.ps a2\n"
        "  rsync\n"
        "  movi a2, 0\n"
        "  wsr.windowbase a2\n"
        "  rsync\n"
        "  movi a2, 1\n"
        "  wsr.windowstart a2\n"
        "  movi a2, 0\n"
        "  wsr.intenable a2\n"
        "  movi a2, xtensa_vectors\n"
        "  wsr.vecbase a2\n"
        "  rsync\n"
        "  movi a0, 0\n"
        "  movi a2, esp32s3_core1_stack\n"
        "  l32i a1, a2, 0\n"
        "  movi a2, esp32s3_core1_entry\n"
        "  l32i a4, a2, 0\n"
        "  callx4 a4\n"
        ".text\n");
void esp32s3_core1_boot(void);

void esp32s3_core1_start(void (*entry)(void), void *stack, size_t size) {
  esp32s3_core1_entry = entry;
  esp32s3_core1_stack = (void *)(((uintptr_t)stack + size) & ~(uintptr_t)15U);
  pbl_writel(CORE_1_CLOCK | CORE_1_RESET, CORE_1_CONTROL_0);
  pbl_writel(CORE_1_CLOCK, CORE_1_CONTROL_0);
  ROM_SET_APPCPU_BOOT_ADDR((uint32_t)(uintptr_t)esp32s3_core1_boot);
}

void esp32s3_core1_clock(bool on) {
  // A flash write waits for core 1 only while this says it can answer
  if (!on) {
    esp32s3_core1_on = false;
  }
  pbl_writel(on ? CORE_1_CLOCK : 0U, CORE_1_CONTROL_0);
  esp32s3_core1_on = on;
}

void esp32s3_core1_pause(void) {
  if (esp32s3_core1_on) {
    const uint32_t ask = esp32s3_core1_asked + 1U;
    esp32s3_core1_asked = ask;
    while (esp32s3_core1_answered != ask) {
    }
  }
}

void esp32s3_core1_resume(void) {
  esp32s3_core1_done = esp32s3_core1_asked;
}
