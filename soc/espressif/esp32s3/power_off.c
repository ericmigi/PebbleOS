/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "power_off.h"

#include <errno.h>

#include <pbl/kernel/delay.h>
#ifdef CONFIG_SHELL
#include <pbl/shell/shell.h>
#endif
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/reboot.h>
#include <pbl/kernel/section.h>

#include <devicetree/regs.h>
#include <hardware/esp32c3_gpio.h>

#define RTC(offset)  (PBL_DT_REG_RTC_CNTL + (offset))
#define GPIO(offset) (PBL_DT_REG_GPIO + ESP32C3_GPIO_##offset##_OFFSET)
#define RTC_IO_CLK   0x60008904U
#define RTC_MUX      PBL_BIT(19)
#ifdef CONFIG_BOARD_BOOX_PICCO
#define KEY         PBL_BIT(2)
#define RTC_KEY_PAD 0x6000848cU
// Hold the latch high and switch the active-low peripheral rail off last.
#define HIGH_PADS (PBL_BIT(4) | PBL_BIT(0))
#define LOW_PADS  (PBL_BIT(10) | PBL_BIT(16))
// CLK, CMD and DAT0..3 are GPIO39..44. GPIO38 is card detect.
#define SD_OUTPUTS   PBL_GENMASK(44 - 32, 39 - 32)
#define SD_HOLDS     PBL_GENMASK(44 - 21, 39 - 21)
#define DIG_PAD_HOLD RTC(0xdc)
#else
#define RTC_KEY_PAD     0x60008490U
#define KEY             PBL_BIT(3)
// GPIO1 is the peripheral rail. GPIO2 and GPIO5 are active-low supplies.
#define HIGH_PADS       (PBL_BIT(1) | PBL_BIT(2) | PBL_BIT(5) | PBL_BIT(14))
#define LOW_PADS        (PBL_BIT(8) | PBL_BIT(9))
#endif
#define SLEEP_PADS      (HIGH_PADS | LOW_PADS)
#define PAD_HOLD        RTC(0xd8)
#define DIG_ISO         RTC(0x94)
#define AUTO_HOLD       PBL_BIT(11)
#define CLEAR_AUTO_HOLD PBL_BIT(10)
#define FORCE_UNHOLD    PBL_BIT(14)

#define WAKE_KEY   PBL_BIT(1)
#define WAKE_TIMER PBL_BIT(3)
#ifdef CONFIG_SHELL
// A full day on the RTC slow clock exceeds 32 bits.
static uint64_t s_timer_ticks;
static uint32_t s_reset_cause;
static uint32_t s_wake_cause;

static uint64_t prv_rtc_time(void) {
  pbl_modifyl(0, PBL_BIT(31), RTC(0x0c));
  uint32_t lo = pbl_readl(RTC(0x10));
  return ((uint64_t)(pbl_readl(RTC(0x14)) & 0xffffU) << 32) | lo;
}

static int prv_sleep_test(const struct pbl_shell *sh, size_t argc, char **argv) {
  unsigned long seconds = 5;
  if (argc == 2 && (pbl_shell_strtoul(argv[1], &seconds) || !seconds || seconds > 86400)) {
    pbl_shell_error(sh, "Expected a duration of 1 to 86400 seconds");
    return -EINVAL;
  }

  uint64_t ms = pbl_uptime_ms();
  uint64_t ticks = prv_rtc_time();
  pbl_sleep_ms(50);
  ticks = prv_rtc_time() - ticks;
  ms = pbl_uptime_ms() - ms;
  if (ms == 0 || ms > 500 || ticks < 20 * ms || ticks > 250 * ms) {
    pbl_shell_error(sh, "RTC timer calibration failed");
    return -EIO;
  }
  s_timer_ticks = ticks * seconds * 1000 / ms;
  pbl_shell_print(sh, "Deep sleep for %lu s or until the power key is pressed", seconds);
  pbl_power_off();
}

static int prv_wake_status(const struct pbl_shell *sh, size_t argc, char **argv) {
  pbl_shell_print(sh, "CPU0 reset 0x%x, RTC wake 0x%x (%s)", (unsigned)s_reset_cause,
                  (unsigned)s_wake_cause,
                  s_reset_cause != 5            ? "regular boot"
                  : (s_wake_cause & WAKE_TIMER) ? "timer"
                  : (s_wake_cause & WAKE_KEY)   ? "power key"
                                                : "other");
  // Reopening USB serial can reset the CPU after deep sleep. The RTC cause
  // survives that reset, so report it separately from the current boot.
  if (s_reset_cause != 5 && (s_wake_cause & (WAKE_TIMER | WAKE_KEY))) {
    pbl_shell_print(sh, "Latched RTC wake: %s",
                    (s_wake_cause & WAKE_TIMER) ? "timer" : "power key");
  }
  return 0;
}
PBL_SHELL_SUBCMD_ADD(sub_sys, sleep_test, nullptr, "Deep sleep [seconds] (1-86400, default 5)",
                     prv_sleep_test, 1, 1);
PBL_SHELL_SUBCMD_ADD(sub_sys, wake, nullptr, "Show reset and RTC wake causes", prv_wake_status, 1,
                     0);
#endif

#ifdef CONFIG_BOARD_BOOX_PICCO
static void prv_sleep_levels(void) {
  // Park the SD bus and both RESET lines before gating their shared supply.
  pbl_writel(SD_OUTPUTS, GPIO(OUT1_W1TC));
  pbl_writel(LOW_PADS, GPIO(OUT_W1TC));
  for (unsigned pin = 0; pin <= 44; ++pin) {
    if (pin != 10 && pin != 16 && pin < 39) {
      continue;
    }
    pbl_writel(GPIO_FUNC_OUT_GPIO, PBL_DT_REG_GPIO + ESP32C3_GPIO_FUNC_OUT_SEL_CFG_OFFSET(pin));
    pbl_modifyl(IO_MUX_MCU_SEL_MASK | IO_MUX_FUN_PU | IO_MUX_FUN_PD,
                PBL_FIELD_PREP(IO_MUX_MCU_SEL_MASK, IO_MUX_FUNC_GPIO),
                PBL_DT_REG_IO_MUX + ESP32C3_IO_MUX_GPIO_OFFSET(pin));
  }
  pbl_writel(SD_OUTPUTS, GPIO(ENABLE1_W1TS));
  pbl_writel(LOW_PADS, GPIO(ENABLE_W1TS));
  pbl_modifyl(0, SD_HOLDS, DIG_PAD_HOLD);
  pbl_modifyl(0, LOW_PADS, PAD_HOLD);
  // GPIO4 and GPIO0 are outputs from early init.
  pbl_writel(HIGH_PADS, GPIO(OUT_W1TS));
}
#else
static void prv_sleep_levels(void) {
  pbl_writel(HIGH_PADS, GPIO(OUT_W1TS));
  pbl_writel(LOW_PADS, GPIO(OUT_W1TC));
  for (unsigned pin = 0; pin <= 14; pin++) {
    if (SLEEP_PADS & PBL_BIT(pin)) {
      pbl_writel(GPIO_FUNC_OUT_GPIO, PBL_DT_REG_GPIO + ESP32C3_GPIO_FUNC_OUT_SEL_CFG_OFFSET(pin));
      pbl_modifyl(IO_MUX_MCU_SEL_MASK, PBL_FIELD_PREP(IO_MUX_MCU_SEL_MASK, IO_MUX_FUNC_GPIO),
                  PBL_DT_REG_IO_MUX + ESP32C3_IO_MUX_GPIO_OFFSET(pin));
    }
  }
  pbl_writel(SLEEP_PADS, GPIO(ENABLE_W1TS));
}

#endif

void esp32s3_reader_release_sleep_pins(void) {
#ifdef CONFIG_SHELL
  s_reset_cause = pbl_readl(RTC(0x38)) & 0x3fU;
  s_wake_cause = pbl_readl(RTC(0x130)) & 0x1ffffU;
#endif
#ifdef CONFIG_BOARD_BOOX_PICCO
  // CrossPoint parks both RESET lines and the entire SD bus low for sleep.
  // Restore the latch and peripheral supply before releasing the pad holds.
  // Early init has already done so on Picco.
#else
  // Establish safe levels before releasing the output pad latches after wake.
  prv_sleep_levels();
#endif
  pbl_modifyl(AUTO_HOLD, CLEAR_AUTO_HOLD | FORCE_UNHOLD, DIG_ISO);
  pbl_modifyl(SLEEP_PADS, 0, PAD_HOLD);
#ifdef CONFIG_BOARD_BOOX_PICCO
  // SDMMC GPIO39..44 map to digital hold bits 18..23.
  pbl_modifyl(SD_HOLDS, 0, DIG_PAD_HOLD);
  // EXT1 routes the power key through RTC IO. Give GPIO2 back to gpio-keys.
  pbl_modifyl(KEY, 0, PAD_HOLD);
#endif
  pbl_modifyl(0, PBL_BIT(31), RTC_IO_CLK);
  pbl_modifyl(RTC_MUX | PBL_BIT(16), 0, RTC_KEY_PAD);
}

static void prv_wait_key_up(enum pbl_sys_off_mode mode, void *user_data) {
  while (!(pbl_readl(GPIO(IN)) & KEY)) {
    pbl_sleep_ms(50);
  }
}

PBL_SYS_OFF_HANDLER_DEFINE(reader_key_release, PBL_SYS_OFF_POWER_OFF_PREPARE, PBL_SYS_OFF_PRIO_LOW,
                           prv_wait_key_up, nullptr);

PBL_SECTION_RAM void pbl_soc_power_off(void) {
  // The display prepare handler has switched its booster off. Keep RESET high on X4 Pro
  // and low on Picco where the peripheral supply switches off.
  prv_sleep_levels();
  pbl_modifyl(0, SLEEP_PADS, PAD_HOLD);
  pbl_modifyl(0, PBL_BIT(31), RTC_IO_CLK);
  // RTC GPIO3 (Picco GPIO2) input, pull-up, no pull-down. Enable input during sleep.
  pbl_modifyl(PBL_BIT(28) | PBL_GENMASK(18, 17) | PBL_BIT(14),
              PBL_BIT(27) | RTC_MUX | PBL_BIT(16) | PBL_BIT(15) | PBL_BIT(13), RTC_KEY_PAD);
  pbl_writel(PBL_BIT(22) | KEY, RTC(0xe0)); // Clear old EXT1 cause and select GPIO3 or GPIO2.
  pbl_modifyl(PBL_BIT(31), 0, RTC(0x64));   // EXT1_ANY_LOW.
  uint32_t wake = WAKE_KEY;
#ifdef CONFIG_SHELL
  if (s_timer_ticks != 0) {
    const uint64_t alarm = prv_rtc_time() + s_timer_ticks;
    pbl_writel((uint32_t)alarm, RTC(0x04));
    pbl_writel((uint32_t)(alarm >> 32) & 0xffffU, RTC(0x08));
    pbl_writel(PBL_BIT(10), RTC(0x4c));
    pbl_modifyl(0, PBL_BIT(16), RTC(0x08));
    wake |= WAKE_TIMER;
  }
#endif
  pbl_writel(wake << 15, RTC(0x3c));
  pbl_modifyl(PBL_BIT(20) | PBL_BIT(18), 0, RTC(0x88)); // Keep RTC peripheral and pulls on.
  pbl_modifyl(PBL_BIT(31) | PBL_BIT(30) | FORCE_UNHOLD, AUTO_HOLD, DIG_ISO);
  pbl_modifyl(PBL_BIT(20) | PBL_BIT(19), PBL_BIT(31), RTC(0x90)); // Power down digital domain.
  pbl_modifyl(PBL_BIT(13), 0, RTC(0));
  pbl_modifyl(PBL_BIT(31) | PBL_BIT(30) | PBL_BIT(28) | PBL_BIT(27), 0, RTC(0x34));
  pbl_modifyl(PBL_BIT(22), PBL_BIT(21), RTC(0x7c)); // Hand VDD_SPI to the sleep FSM.
  ((void (*)(void (*)(void), size_t))0x4000072cU)(
      nullptr, 0); // esp_rom_set_rtc_wake_addr: cold boot on wake.
  pbl_writel(0, RTC(0x68));
  pbl_writel(3, RTC(0x4c));
  pbl_modifyl(0, PBL_BIT(1) | PBL_BIT(31), RTC(0x18)); // Clear reject cause and enter sleep.
  while (!(pbl_readl(RTC(0x44)) & 3)) {
  }
  pbl_soc_reset(); // A successful deep-sleep wake starts at the ROM reset vector.
}
