/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "sleep_window.h"

#include <pbl/kernel/delay.h>
#include <pbl/kernel/idle.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/soc/esp32s3/idle.h>
#include <pbl/util/size.h>

#include <devicetree/regs.h>
#include <hardware/esp32c3_gpio.h>
#include <hardware/esp32s3_wdt.h>
#include <pbl_arch_xtensa.h>

#define RTC(off)    (PBL_DT_REG_RTC_CNTL + (off))
#define GPIO_PIN(n) (PBL_DT_REG_GPIO + ESP32C3_GPIO_PIN_OFFSET(n))
#define GPIO_IN     (PBL_DT_REG_GPIO + ESP32C3_GPIO_IN_OFFSET)
#define SYST(reg)   (PBL_DT_REG_ESP_ESP32C3_SYSTIMER + ESP32C3_SYSTIMER_##reg##_OFFSET)
#define WAKE_GPIO   PBL_BIT(2)
#define WAKE_TIMER  PBL_BIT(3)
#define WAKE_BT     PBL_BIT(10)
#define EVENTS      (WAKE_GPIO | WAKE_TIMER | WAKE_BT)
#define SLEEP_IRQS  (PBL_BIT(0) | PBL_BIT(1))
#define USB_STAT    21U
#define ROM_I2C_WRITE_MASK \
  ((void (*)(uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t))0x40005d6cU)

static volatile bool s_ready, s_frontlight, s_idle_link;
static uint32_t s_link_wakes;
static struct esp32s3_sleep_retry s_retry;
static volatile uint64_t s_radio_deadline;
static struct esp32s3_sleep_stats s_stats;

static uint64_t prv_systimer_now(void) {
  pbl_writel(SYSTIMER_UNIT_OP_UPDATE, SYST(UNIT0_OP));
  (void)PBL_POLL_BUSY_US((pbl_readl(SYST(UNIT0_OP)) & SYSTIMER_UNIT_OP_VALUE_VALID) != 0U, 0U, 10U);
  return ((uint64_t)(pbl_readl(SYST(UNIT0_VALUE_HI)) & SYSTIMER_VALUE_HI_MASK) << 32) |
         pbl_readl(SYST(UNIT0_VALUE_LO));
}

// The comparator's target, when the clock event device is armed
static uint64_t prv_systimer_target(void) {
  if ((pbl_readl(SYST(INT_ENA)) & SYSTIMER_INT_TARGET0) == 0U) {
    return UINT64_MAX;
  }
  return ((uint64_t)(pbl_readl(SYST(TARGET0_HI)) & SYSTIMER_VALUE_HI_MASK) << 32) |
         pbl_readl(SYST(TARGET0_LO));
}

// Restarted on a new value; the comparator, reloaded, raises a target already passed at once
static void prv_systimer_resume(uint64_t value) {
  pbl_writel((uint32_t)(value >> 32) & SYSTIMER_VALUE_HI_MASK,
             PBL_DT_REG_ESP_ESP32C3_SYSTIMER + 0x0cU);
  pbl_writel((uint32_t)value, PBL_DT_REG_ESP_ESP32C3_SYSTIMER + 0x10U);
  pbl_writel(1U, PBL_DT_REG_ESP_ESP32C3_SYSTIMER + 0x5cU);
  pbl_modifyl(SYSTIMER_CONF_TARGET0_WORK_EN, SYSTIMER_CONF_TIMER_UNIT0_WORK_EN, SYST(CONF));
  pbl_writel(SYSTIMER_COMP_LOAD, SYST(COMP0_LOAD));
  pbl_modifyl(0U, SYSTIMER_CONF_TARGET0_WORK_EN, SYST(CONF));
}

static uint64_t prv_rtc_now(void) {
  pbl_modifyl(0U, PBL_BIT(31), RTC(0x0c));
  return ((uint64_t)(pbl_readl(RTC(0x14)) & 0xffffU) << 32) | pbl_readl(RTC(0x10));
}

void esp32s3_sleep_set_radio_window(uint32_t duration_us) {
  pbl_irq_lock();
  if (duration_us) {
    s_stats.radio_windows++;
  }
  s_radio_deadline = duration_us ? prv_systimer_now() + (uint64_t)duration_us * 16U : 0;
  pbl_irq_unlock();
}

struct esp32s3_sleep_stats esp32s3_sleep_stats(void) {
  pbl_irq_lock();
  struct esp32s3_sleep_stats stats = s_stats;
  const uint64_t now = prv_systimer_now();
  stats.reset_cause = pbl_readl(RTC(0x38)) & 0x3fU;
  stats.flags = s_ready | (s_idle_link << 1) | (s_frontlight << 2) |
                (!!(pbl_readl(GPIO_IN) & PBL_BIT(USB_STAT)) << 3) |
                ((now < s_retry.cautious_until) << 4);
  stats.wait_ms = now < s_retry.resume ? (s_retry.resume - now) / S3_TICKS_MS : 0;
  pbl_irq_unlock();
  return stats;
}

void esp32s3_sleep_link(uint16_t interval, uint16_t latency, uint8_t reason) {
  pbl_irq_lock();
  const bool idle = interval >= 36;
  s_stats.interval = interval;
  s_stats.latency = latency;
  if (!interval) {
    const uint64_t now = prv_systimer_now();
    s_stats.disconnects++;
    s_stats.last_reason = reason;
    s_stats.last_drop_ms = now / S3_TICKS_MS;
    if (reason == 0x08) {
      s_stats.timeouts++;
      if (s_ready && s_stats.wakes != s_link_wakes) {
        esp32s3_sleep_backoff(&s_retry, now);
        s_stats.retries++;
      }
    }
    s_link_wakes = s_stats.wakes;
    s_radio_deadline = 0;
  }
  if (idle && !s_idle_link) {
    s_link_wakes = s_stats.wakes;
  }
  s_idle_link = idle;
  pbl_irq_unlock();
}

void esp32s3_sleep_frontlight(bool on) {
  s_frontlight = on;
}

void esp32s3_sleep_init(void) {
  // ESP32-S3 DIG_REG sleep bias for retained XTAL, same setting as ESP-IDF.
  ROM_I2C_WRITE_MASK(0x6d, 1, 5, 4, 0, 23);
  ROM_I2C_WRITE_MASK(0x6d, 1, 7, 4, 0, 23);
  s_ready = true;
}

// Calibrate with both clocks running. Leave a 50 ms awake-clock window every 30 s.
static uint32_t prv_period(uint64_t now) {
  static uint64_t start, rtc, next;
  static uint32_t period;
  if (now < next) {
    return period;
  }
  if (!start) {
    start = now;
    rtc = prv_rtc_now();
    return 0;
  }
  const uint64_t elapsed = now - start;
  if (elapsed < 50U * S3_TICKS_MS) {
    return 0;
  }
  const uint64_t cycles = (prv_rtc_now() - rtc) & ESP32C3_IDLE_RTC_MASK;
  start = 0;
  period = 0;
  if (elapsed <= ESP32C3_SYSTIMER_HZ && cycles >= elapsed / 400U && cycles <= elapsed / 40U) {
    period = (elapsed << 16) / cycles;
    next = now + 30ULL * ESP32C3_SYSTIMER_HZ;
  }
  return period;
}

// Only enable level wake for the X4 Pro buttons, panel, touch and USB.
static const uint8_t s_pins[] = {0, 3, 6, 7, 10, USB_STAT};
static uint32_t s_saved[PBL_ARRAY_SIZE(s_pins)];

static void prv_arm_pins(void) {
  const uint32_t levels = pbl_readl(GPIO_IN);
  for (unsigned i = 0; i < PBL_ARRAY_SIZE(s_pins); i++) {
    const unsigned pin = s_pins[i];
    const uint32_t val = pbl_readl(GPIO_PIN(pin));
    s_saved[i] = val;
    if (pin == USB_STAT || (val & GPIO_PIN_INT_ENA_MASK)) {
      const unsigned type = (levels & PBL_BIT(pin)) ? GPIO_INT_TYPE_LOW : GPIO_INT_TYPE_HIGH;
      pbl_writel((val & ~GPIO_PIN_INT_TYPE_MASK) | GPIO_PIN_WAKEUP_ENABLE |
                     PBL_FIELD_PREP(GPIO_PIN_INT_TYPE_MASK, type),
                 GPIO_PIN(pin));
    }
  }
}

static void prv_wdt(uint32_t config, uint32_t cycles) {
  pbl_writel(ESP32S3_WDT_WKEY, RTC(0xb0));
  pbl_writel(cycles, RTC(0x9c));
  pbl_writel(config, RTC(0x98));
  pbl_writel(PBL_BIT(31), RTC(0xac));
  pbl_writel(0, RTC(0xb0));
}

// Keep the CPU, modem, SRAM, flash and PSRAM powered. Restore the RTC register
// fields after each attempt so deep sleep and soft reset see the original setup.
struct sleep_reg {
  uint32_t address, clear, set;
};
static const struct sleep_reg s_regs[] = {
  {RTC(0), 0, PBL_BIT(13) | PBL_BIT(11) | PBL_BIT(9) | PBL_BIT(7)}, // XTAL and PLL
  {RTC(0x74), 0, PBL_BIT(28)},                                      // XTAL global clock
  {RTC(0x7c), PBL_BIT(21), 0},                                      // VDDSDIO
  {RTC(0x80), PBL_GENMASK(21, 18) | PBL_BIT(16) | PBL_BIT(14), 0},  // bias
  {RTC(0x84), 0, PBL_BIT(31)},                                      // regulator
  {RTC(0x88), PBL_BIT(20), PBL_BIT(11) | PBL_BIT(8)},               // RTC memory
  {RTC(0x8c), PBL_GENMASK(19, 12), 15U << 12},                      // digital regulator drive
  {RTC(0x90), PBL_GENMASK(31, 28), PBL_BIT(4)},                     // digital domains
  {RTC(0xd8), 0, PBL_BIT(PBL_DT_PROP_POWER_LATCH_GPIOS)},
  {RTC(0x3c), PBL_GENMASK(31, 15), EVENTS << 15},
  {RTC(0x68), PBL_GENMASK(29, 12), PBL_BIT(30) | (EVENTS << 12)},
};

static void prv_enter(void) {
  if (!s_ready || s_frontlight || !s_idle_link) {
    pbl_cpu_idle();
    return;
  }
  const uint64_t now = prv_systimer_now();
  const uint32_t period = prv_period(now);
  const uint32_t wdt = pbl_readl(RTC(0x98));
  const uint64_t kernel = esp32s3_sleep_limit(&s_retry, now, prv_systimer_target());
  const uint32_t ticks = esp32s3_sleep_window(now, kernel, s_radio_deadline, period,
                                              pbl_readl(GPIO_IN) & PBL_BIT(USB_STAT),
                                              wdt & (PBL_BIT(31) | PBL_BIT(12)));
  if (!ticks || (pbl_readl(RTC(0x08)) & PBL_BIT(16))) {
    pbl_cpu_idle();
    return;
  }

  const uint32_t wdt_cycles = pbl_readl(RTC(0x9c));
  // The RTC watchdog still runs if the digital clocks never restart.
  prv_wdt(PBL_BIT(31) | (4U << 28) | (7U << 16) | (7U << 13) | PBL_BIT(11), 150000U);
  uint32_t saved[PBL_ARRAY_SIZE(s_regs)];
  for (unsigned i = 0; i < PBL_ARRAY_SIZE(s_regs); i++) {
    saved[i] = pbl_readl(s_regs[i].address);
    pbl_writel((saved[i] & ~s_regs[i].clear) | s_regs[i].set, s_regs[i].address);
  }
  const uint32_t timer1 = pbl_readl(RTC(0x1c));
  const uint32_t xtal_wait = esp32c3_idle_ticks_to_rtc(4000U, period);
  pbl_writel((timer1 & 0x3fU) | (1U << 24) | (xtal_wait << 14) | (4U << 6), RTC(0x1c));
  prv_arm_pins();
  const uint64_t start = prv_rtc_now();
  const uint64_t wake = (start + ticks) & ESP32C3_IDLE_RTC_MASK;
  pbl_writel((uint32_t)wake, RTC(0x04));
  pbl_writel((uint32_t)(wake >> 32), RTC(0x08));
  pbl_writel(PBL_BIT(10) | SLEEP_IRQS, RTC(0x4c));
  pbl_modifyl(0, PBL_BIT(16), RTC(0x08));
  pbl_modifyl(0, PBL_BIT(1), RTC(0x18));
  const uint64_t sys_start = prv_systimer_now();
  const uint64_t rtc_start = prv_rtc_now();
  if (!(xtensa_sr_read(interrupt) & xtensa_sr_read(intenable)) &&
      !(pbl_readl(GPIO_IN) & PBL_BIT(USB_STAT))) {
    pbl_modifyl(SYSTIMER_CONF_TIMER_UNIT0_WORK_EN, 0, SYST(CONF));
    pbl_modifyl(0, PBL_BIT(31), RTC(0x18));
    // Cycle counter stalls with the CPU. Bound the wait for rejection or wake.
    unsigned spins = 100000U;
    while (!(pbl_readl(RTC(0x44)) & SLEEP_IRQS) && --spins) {
    }
    const uint32_t raw = pbl_readl(RTC(0x44));
    pbl_modifyl(PBL_BIT(31), 0, RTC(0x18));
    const uint64_t delta = esp32c3_idle_rtc_to_ticks(rtc_start, prv_rtc_now(), period);
    prv_systimer_resume(sys_start + delta);
    if (raw & PBL_BIT(0)) {
      s_stats.wakes++;
      s_stats.ticks += delta;
      if (delta / 16U > s_stats.max_sleep_us) {
        s_stats.max_sleep_us = delta / 16U;
      }
    } else {
      s_stats.rejects++;
    }
    if (!spins || sys_start + delta >= s_radio_deadline) {
      s_ready = false;
      s_stats.faults++;
      s_stats.stalled += !spins;
      s_stats.late += sys_start + delta >= s_radio_deadline;
    }
  }
  pbl_modifyl(PBL_BIT(16), 0, RTC(0x08));
  pbl_writel(PBL_BIT(10) | SLEEP_IRQS, RTC(0x4c));
  for (unsigned i = 0; i < PBL_ARRAY_SIZE(s_pins); i++) {
    pbl_writel(s_saved[i], GPIO_PIN(s_pins[i]));
  }
  for (unsigned i = PBL_ARRAY_SIZE(s_regs); i; i--) {
    pbl_writel(saved[i - 1], s_regs[i - 1].address);
  }
  pbl_writel(timer1, RTC(0x1c));
  prv_wdt(wdt, wdt_cycles);
}

const struct pbl_idle_state pbl_soc_idle_states[] = {
  [SOC_ESP32S3_IDLE_WFI] = {.name = "wfi", .min_ticks = 1, .enter = pbl_cpu_idle},
  [SOC_ESP32S3_IDLE_RADIO_SLEEP] = {
    .name = "light", .min_ticks = 6, .exit_ticks = 1, .enter = prv_enter
  },
};
const size_t pbl_soc_num_idle_states = PBL_ARRAY_SIZE(pbl_soc_idle_states);
