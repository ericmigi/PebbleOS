/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "esp32_timer.h"

#include <pbl/drivers/timer.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/section.h>
#include <pbl/util/bits.h>

#include <devicetree/regs.h>

// TIMG0 LACT: 64-bit APB timer whose prescaler updates cleanly across DFS.
#define TIMG0          0x3ff5f000U
#define LACT_CONFIG    (TIMG0 + 0x70U)
#define LACT_LO        (TIMG0 + 0x78U)
#define LACT_HI        (TIMG0 + 0x7cU)
#define LACT_UPDATE    (TIMG0 + 0x80U)
#define LACT_ALARM_LO  (TIMG0 + 0x84U)
#define LACT_ALARM_HI  (TIMG0 + 0x88U)
#define LACT_LOAD_LO   (TIMG0 + 0x8cU)
#define LACT_LOAD_HI   (TIMG0 + 0x90U)
#define LACT_LOAD      (TIMG0 + 0x94U)
#define INT_ENA        (TIMG0 + 0x98U)
#define INT_RAW        (TIMG0 + 0x9cU)
#define INT_CLR        (TIMG0 + 0xa4U)
#define LACT_INT       PBL_BIT(3)
#define LACT_EN        PBL_BIT(31)
#define LACT_INCREASE  PBL_BIT(30)
#define LACT_DIV_MASK  PBL_GENMASK(28, 13)
#define LACT_LEVEL_INT PBL_BIT(11)
#define LACT_ALARM_EN  PBL_BIT(10)
#define TIMER_DIVIDER  (PBL_DT_PROP_CLK_APB_CLOCK_FREQUENCY / ESP32_LACT_HZ)
#define LACT_BASE_CFG \
  (LACT_EN | LACT_INCREASE | PBL_FIELD_PREP(LACT_DIV_MASK, TIMER_DIVIDER) | LACT_LEVEL_INT)

static PBL_SECTION_RAM uint64_t prv_now_ticks(void) {
  uint32_t lo_start = pbl_readl(LACT_LO);
  uint32_t div = PBL_FIELD_GET(LACT_DIV_MASK, pbl_readl(LACT_CONFIG));
  uint32_t lo;
  uint32_t hi;

  pbl_writel(1U, LACT_UPDATE);
  do {
    lo = pbl_readl(LACT_LO);
  } while (lo == lo_start && div-- > 0U);

  do {
    lo_start = lo;
    hi = pbl_readl(LACT_HI);
    lo = pbl_readl(LACT_LO);
  } while (lo != lo_start);

  return ((uint64_t)hi << 32) | lo;
}

PBL_SECTION_RAM uint64_t esp32_timer_now_us(void) {
  return prv_now_ticks() * ESP32_LACT_US_PER_TICK;
}

PBL_SECTION_RAM uint64_t esp32_timer_alarm_get_us(void) {
  if ((pbl_readl(INT_ENA) & LACT_INT) == 0U) {
    return UINT64_MAX;
  }
  if ((pbl_readl(INT_RAW) & LACT_INT) != 0U) {
    return 0U;
  }
  if ((pbl_readl(LACT_CONFIG) & LACT_ALARM_EN) == 0U) {
    return UINT64_MAX;
  }
  const uint64_t ticks = ((uint64_t)pbl_readl(LACT_ALARM_HI) << 32) | pbl_readl(LACT_ALARM_LO);
  return ticks >= (UINT64_MAX / ESP32_LACT_US_PER_TICK) ? UINT64_MAX
                                                        : ticks * ESP32_LACT_US_PER_TICK;
}

// Caller must hold interrupts locked.
static PBL_SECTION_RAM bool prv_alarm_set_ticks(uint64_t target_ticks) {
  const uint32_t cfg = pbl_readl(LACT_CONFIG) & ~LACT_ALARM_EN;

  pbl_writel(cfg, LACT_CONFIG);
  pbl_writel(LACT_INT, INT_CLR);
  pbl_writel((uint32_t)target_ticks, LACT_ALARM_LO);
  pbl_writel((uint32_t)(target_ticks >> 32), LACT_ALARM_HI);
  pbl_writel(pbl_readl(INT_ENA) | LACT_INT, INT_ENA);
  pbl_writel(cfg | LACT_ALARM_EN, LACT_CONFIG);
  return prv_now_ticks() < target_ticks || (pbl_readl(INT_RAW) & LACT_INT) != 0U;
}

PBL_SECTION_RAM bool esp32_timer_alarm_set_us(uint64_t target_us) {
  return prv_alarm_set_ticks(target_us / ESP32_LACT_US_PER_TICK);
}

PBL_SECTION_RAM uint64_t esp32_timer_suspend_ticks(void) {
  const uint64_t ticks = prv_now_ticks();

  pbl_writel(pbl_readl(LACT_CONFIG) & ~(LACT_EN | LACT_ALARM_EN), LACT_CONFIG);
  pbl_writel(pbl_readl(INT_ENA) & ~LACT_INT, INT_ENA);
  pbl_writel(LACT_INT, INT_CLR);
  return ticks;
}

PBL_SECTION_RAM void esp32_timer_resume_ticks(uint64_t ticks, uint32_t apb_mhz) {
  const uint32_t cfg = LACT_EN | LACT_INCREASE |
                       PBL_FIELD_PREP(LACT_DIV_MASK, apb_mhz * ESP32_LACT_US_PER_TICK) |
                       LACT_LEVEL_INT;

  pbl_writel((uint32_t)ticks, LACT_LOAD_LO);
  pbl_writel((uint32_t)(ticks >> 32), LACT_LOAD_HI);
  pbl_writel(1U, LACT_LOAD);
  pbl_writel(LACT_INT, INT_CLR);
  pbl_writel(cfg, LACT_CONFIG);
}

static uint32_t prv_read(const struct pbl_clocksource *cs) {
  (void)cs;
  return (uint32_t)prv_now_ticks();
}

static void prv_stop(const struct pbl_clockevent *ce) {
  (void)ce;
  pbl_modifyl(LACT_ALARM_EN, 0U, LACT_CONFIG);
  pbl_modifyl(LACT_INT, 0U, INT_ENA);
  pbl_writel(LACT_INT, INT_CLR);
}

static void prv_set_next(const struct pbl_clockevent *ce, uint32_t delta) {
  prv_stop(ce);
  uint64_t target = prv_now_ticks() + delta;
  while (!prv_alarm_set_ticks(target)) {
    target = prv_now_ticks() + 10U;
  }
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
    PBL_CLOCKEVENT_INIT(s_clockevent, "esp32-timer", prv_init, nullptr, &s_event_ops, 10, 1U << 30);

const struct pbl_clocksource *const pbl_system_clocksource = &s_clocksource;
const struct pbl_clockevent *const pbl_system_clockevent = &s_clockevent;

static void prv_isr(void) {
  prv_stop(&s_clockevent);
  pbl_clockevent_handler(&s_clockevent);
}
PBL_IRQ_CONNECT(TG0_LACT, 1, prv_isr, , 0);

static int prv_init(const struct pbl_device *dev) {
  static bool started;
  if (!started) {
    pbl_writel(0U, LACT_CONFIG);
    pbl_writel(0U, LACT_LOAD_LO);
    pbl_writel(0U, LACT_LOAD_HI);
    pbl_writel(UINT32_MAX, LACT_ALARM_LO);
    pbl_writel(UINT32_MAX, LACT_ALARM_HI);
    pbl_writel(1U, LACT_LOAD);
    pbl_writel(LACT_INT, INT_CLR);
    pbl_writel(LACT_BASE_CFG, LACT_CONFIG);
    prv_stop(&s_clockevent);
    pbl_irq_enable(PBL_IRQN(TG0_LACT));
    started = true;
  }
  if (dev == &s_clocksource.dev) {
    pbl_clocksource_set_hz(&s_clocksource, ESP32_LACT_HZ);
  } else {
    pbl_clockevent_set_hz(&s_clockevent, ESP32_LACT_HZ);
  }
  return 0;
}
