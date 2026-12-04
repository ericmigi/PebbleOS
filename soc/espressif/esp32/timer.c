/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/drivers/timer.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>

#include <devicetree/regs.h>

#define TIMG0 0x3ff5f000U
#define CONFIG_REG (TIMG0 + 0x00U)
#define COUNTER_LOW (TIMG0 + 0x04U)
#define COUNTER_HIGH (TIMG0 + 0x08U)
#define SNAPSHOT (TIMG0 + 0x0cU)
#define ALARM_LOW (TIMG0 + 0x10U)
#define ALARM_HIGH (TIMG0 + 0x14U)
#define LOAD_LOW (TIMG0 + 0x18U)
#define LOAD_HIGH (TIMG0 + 0x1cU)
#define LOAD (TIMG0 + 0x20U)
#define INTERRUPT_ENABLE (TIMG0 + 0x98U)
#define INTERRUPT_CLEAR (TIMG0 + 0xa4U)
#define TIMER0 1U
#define ALARM_ENABLE (1U << 10)
#define TIMER_DIVIDER (PBL_DT_PROP_CLK_APB_CLOCK_FREQUENCY / 1000000U)
#define TIMER_CONFIG ((1U << 31) | (1U << 30) | (TIMER_DIVIDER << 13) | (1U << 11))

static uint64_t prv_snapshot(void) {
  pbl_writel(0, SNAPSHOT);
  return (uint64_t)pbl_readl(COUNTER_HIGH) << 32 | pbl_readl(COUNTER_LOW);
}

static uint32_t prv_read(const struct pbl_clocksource *cs) {
  return (uint32_t)prv_snapshot();
}

static void prv_stop(const struct pbl_clockevent *ce) {
  pbl_modifyl(ALARM_ENABLE, 0, CONFIG_REG);
  pbl_modifyl(TIMER0, 0, INTERRUPT_ENABLE);
  pbl_writel(TIMER0, INTERRUPT_CLEAR);
}

static void prv_set_next(const struct pbl_clockevent *ce, uint32_t delta) {
  prv_stop(ce);
  const uint64_t target = prv_snapshot() + delta;
  pbl_writel((uint32_t)target, ALARM_LOW);
  pbl_writel((uint32_t)(target >> 32), ALARM_HIGH);
  pbl_modifyl(0, TIMER0, INTERRUPT_ENABLE);
  pbl_modifyl(0, ALARM_ENABLE, CONFIG_REG);
}

static int prv_init(const struct pbl_device *dev);
static const struct pbl_clocksource_ops s_source_ops = {.read = prv_read};
static const struct pbl_clockevent_ops s_event_ops = {
  .set_next = prv_set_next,
  .shutdown = prv_stop,
};

PBL_DEVICE_STATE_DEFINE(s_clocksource);
static const struct pbl_clocksource s_clocksource =
    PBL_CLOCKSOURCE_INIT(s_clocksource, "esp32-timer", prv_init, nullptr, &s_source_ops, 32);
PBL_DEVICE_STATE_DEFINE(s_clockevent);
static const struct pbl_clockevent s_clockevent =
    PBL_CLOCKEVENT_INIT(s_clockevent, "esp32-timer", prv_init, nullptr, &s_event_ops, 20, 1U << 30);

const struct pbl_clocksource *const pbl_system_clocksource = &s_clocksource;
const struct pbl_clockevent *const pbl_system_clockevent = &s_clockevent;

static void prv_isr(void) {
  prv_stop(&s_clockevent);
  pbl_clockevent_handler(&s_clockevent);
}
PBL_IRQ_CONNECT(TG0_T0, 1, prv_isr, , 0);

static int prv_init(const struct pbl_device *dev) {
  static bool started;
  if (!started) {
    pbl_writel(0, CONFIG_REG);
    pbl_writel(0, LOAD_LOW);
    pbl_writel(0, LOAD_HIGH);
    pbl_writel(0, LOAD);
    pbl_writel(TIMER_CONFIG, CONFIG_REG);
    prv_stop(&s_clockevent);
    pbl_irq_enable(PBL_IRQN(TG0_T0));
    started = true;
  }
  if (dev == &s_clocksource.dev) {
    pbl_clocksource_set_hz(&s_clocksource, 1000000U);
  } else {
    pbl_clockevent_set_hz(&s_clockevent, 1000000U);
  }
  return 0;
}
