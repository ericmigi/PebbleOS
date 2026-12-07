/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "esp32_intr.h"
#ifdef CONFIG_SOC_ESP32_IDLE_XTAL_2M
#include "esp32_idle.h"
#endif

#include <stdint.h>

#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/util/bits.h>

#include <pbl_arch_xtensa.h>

// Route Core 0 peripheral IRQs to a single level-triggered CPU input.
#define DPORT_BASE      0x3ff00000U
#define MAP_REG(source) (DPORT_BASE + 0x104U + 4U * (source))

#define LINE_KERNEL   2U
#define LINE_DISABLED 16U

#define SOURCE_WORDS 3U

#define STATUS_REG(i) (DPORT_BASE + 0xecU + 4U * (i))
#define FROM_CPU0_REG (DPORT_BASE + 0xdcU)

static uint32_t s_enabled[SOURCE_WORDS];
static uint32_t s_sw_pending[SOURCE_WORDS];
static struct {
  esp32_cpu_isr_t fn;
  void *arg;
} s_cpu_isr[32];

#define IRQ_WORD(irq) ((uint32_t)(irq) / 32U)
#define IRQ_BIT(irq)  PBL_BIT((uint32_t)(irq) % 32U)

static void prv_map(uint32_t source, uint32_t line) {
  pbl_writel(line, MAP_REG(source));
}

esp32_cpu_isr_t esp32_cpu_intr_set(int intr_num, esp32_cpu_isr_t fn, void *arg) {
  if (intr_num < 0 || intr_num >= 32) {
    return nullptr;
  }
  unsigned int key = arch_irq_disable_all();
  esp32_cpu_isr_t prev = s_cpu_isr[intr_num].fn;
  s_cpu_isr[intr_num].fn = fn;
  s_cpu_isr[intr_num].arg = arg;
  arch_irq_restore_all(key);
  return prev;
}

void esp32_cpu_intr_enable(uint32_t mask) {
  unsigned int key = arch_irq_disable_all();
  xtensa_sr_write(intenable, xtensa_sr_read(intenable) | mask);
  arch_irq_restore_all(key);
}

void esp32_cpu_intr_trigger(int intr_num) {
  if (intr_num >= 0 && intr_num < 32) {
    xtensa_sr_write(intset, PBL_BIT((uint32_t)intr_num));
  }
}

void pbl_irq_init(void) {
  xtensa_sr_write(intenable, 0U);
  for (uint32_t source = 0U; source < CONFIG_NUM_IRQS; source++) {
    prv_map(source, LINE_DISABLED);
  }
  pbl_writel(0U, FROM_CPU0_REG);
  prv_map(PBL_SOC_IRQN_FROM_CPU0, LINE_KERNEL);

  xtensa_sr_write(intenable, PBL_BIT(LINE_KERNEL));
}

void pbl_irq_enable(pbl_irq_t irq) {
  unsigned int key = arch_irq_disable_all();

  s_enabled[IRQ_WORD(irq)] |= IRQ_BIT(irq);
  prv_map(irq, LINE_KERNEL);
  if ((s_sw_pending[IRQ_WORD(irq)] & IRQ_BIT(irq)) != 0U) {
    pbl_writel(1U, FROM_CPU0_REG);
  }
  arch_irq_restore_all(key);
}

void pbl_irq_disable(pbl_irq_t irq) {
  unsigned int key = arch_irq_disable_all();

  s_enabled[IRQ_WORD(irq)] &= ~IRQ_BIT(irq);
  prv_map(irq, LINE_DISABLED);
  arch_irq_restore_all(key);
}

bool pbl_irq_is_enabled(pbl_irq_t irq) {
  return (s_enabled[IRQ_WORD(irq)] & IRQ_BIT(irq)) != 0U;
}

void pbl_irq_set_pending(pbl_irq_t irq) {
  unsigned int key = arch_irq_disable_all();

  s_sw_pending[IRQ_WORD(irq)] |= IRQ_BIT(irq);
  pbl_writel(1U, FROM_CPU0_REG);
  arch_irq_restore_all(key);
}

void pbl_irq_clear_pending(pbl_irq_t irq) {
  unsigned int key = arch_irq_disable_all();

  s_sw_pending[IRQ_WORD(irq)] &= ~IRQ_BIT(irq);
  arch_irq_restore_all(key);
}

void xtensa_irq_dispatch(void) {
#ifdef CONFIG_SOC_ESP32_IDLE_XTAL_2M
  esp32_idle_wake_80mhz();
#endif
  const uint32_t active = xtensa_sr_read(interrupt) & xtensa_sr_read(intenable);
  uint32_t direct = active & ~PBL_BIT(LINE_KERNEL);
  while (direct != 0U) {
    const uint32_t bit = direct & -direct;
    const uint32_t n = (uint32_t)PBL_CTZ(bit);
    direct &= ~bit;
    xtensa_sr_write(intclear, bit);
    if (s_cpu_isr[n].fn != nullptr) {
      s_cpu_isr[n].fn(s_cpu_isr[n].arg);
    }
  }
  if ((active & PBL_BIT(LINE_KERNEL)) == 0U) {
    return;
  }

  uint32_t pending[SOURCE_WORDS];

  if ((pbl_readl(STATUS_REG(IRQ_WORD(PBL_SOC_IRQN_FROM_CPU0))) & IRQ_BIT(PBL_SOC_IRQN_FROM_CPU0)) !=
      0U) {
    pbl_writel(0U, FROM_CPU0_REG);
  }

  for (uint32_t i = 0U; i < SOURCE_WORDS; i++) {
    pending[i] = (pbl_readl(STATUS_REG(i)) | s_sw_pending[i]) & s_enabled[i];
  }

  for (uint32_t i = 0U; i < SOURCE_WORDS; i++) {
    while (pending[i] != 0U) {
      const uint32_t bit = pending[i] & -pending[i];
      const uint32_t n = (i * 32U) + (uint32_t)PBL_CTZ(bit);

      pending[i] &= ~bit;
      if ((s_enabled[i] & bit) == 0U) {
        continue;
      }
      s_sw_pending[i] &= ~bit;
#ifdef CONFIG_SOC_ESP32_IDLE_XTAL_2M
      if (n == PBL_SOC_IRQN_UART0) {
        esp32_idle_note_uart_rx();
      }
#endif
      xtensa_isr_table[n]();
    }
  }
}
