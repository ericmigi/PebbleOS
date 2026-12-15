/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "esp32_idle.h"
#ifdef CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP
#include "esp32_idle_math.h"
#endif
#include "esp32_timer.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <pbl/device.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/idle.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/section.h>
#include <pbl/kernel/time.h>
#include <pbl/kernel/work.h>
#include <pbl/soc/esp32/idle.h>
#include <pbl/util/bits.h>
#include <pbl/util/size.h>

#ifdef CONFIG_SHELL
#include <pbl/shell/shell.h>
#endif

#include <devicetree/regs.h>
#include <hardware/esp32c3_gpio.h>

/*
 * Idle power management for classic ESP32 without a 32.768 kHz crystal:
 *
 * - xtal2m: steps CPU/APB from 80 MHz PLL down to 2 MHz XTAL (40 MHz / 20),
 *   powers down the 320 MHz BBPLL and internal analog I2C, drops core voltage
 *   to 1.00 V (DIG_DBIAS_2M), and parks GPIO1 (U0TXD) high-Z. TIMG0 LACT tracks
 *   APB (160 <-> 80 <-> 4) at 500 kHz continuously.
 *
 * - lightsleep (CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP): enters hardware light sleep
 *   (RTC_CNTL_SLEEP_EN) from IRAM with CPU/APB clocks gated, sleep voltage at
 *   0.90 V, and optional VDD_SDIO flash power-down. Keeps 40 MHz XTAL on while
 *   Bluetooth is enabled (BTDM 500 kHz sleep clock), powers XTAL down when BT
 *   is disabled, and resyncs TIMG0 LACT from the calibrated internal RTC clock.
 */

#define DPORT  0x3ff00000U
#define UART0  0x3ff40000U
#define GPIO   0x3ff44000U
#define RTC    0x3ff48000U
#define IO_MUX 0x3ff49000U
#define TIMG0  0x3ff5f000U
#define SYSCON 0x3ff66000U

#define DPORT_MEM_PD_MASK      (DPORT + 0x8cU)
#define DPORT_LSLP_MEM_PD_MASK PBL_BIT(0)

#define GPIO_STATUS_OFFSET 0x0044U

#define UART0_STATUS      (UART0 + 0x1cU)
#define UART_RXFIFO_CNT_M 0x000000ffU
#define UART_TX_ACTIVE_M  (0x00ff0000U | 0x0f000000U)

#define IO_MUX_U0TXD (IO_MUX + 0x88U)
#define IO_MUX_U0RXD (IO_MUX + 0x84U)

#define RTC_OPTIONS0        (RTC + 0x00U)
#define RTC_SLP_TIMER0      (RTC + 0x04U)
#define RTC_SLP_TIMER1      (RTC + 0x08U)
#define RTC_TIME_UPDATE_REG (RTC + 0x0cU)
#define RTC_TIME0           (RTC + 0x10U)
#define RTC_TIME1           (RTC + 0x14U)
#define RTC_STATE0          (RTC + 0x18U)
#define RTC_TIMER1          (RTC + 0x1cU)
#define RTC_TIMER3          (RTC + 0x24U)
#define RTC_TIMER4          (RTC + 0x28U)
#define RTC_TIMER5          (RTC + 0x2cU)
#define RTC_WAKEUP_STATE    (RTC + 0x38U)
#define RTC_INT_RAW         (RTC + 0x40U)
#define RTC_INT_CLR         (RTC + 0x48U)
#define RTC_SLP_REJECT_CONF (RTC + 0x64U)
#define RTC_CLK_CONF        (RTC + 0x70U)
#define RTC_SDIO_CONF       (RTC + 0x74U)
#define RTC_BIAS_CONF       (RTC + 0x78U)
#define RTC_REG             (RTC + 0x7cU)
#define RTC_PWC             (RTC + 0x80U)
#define RTC_DIG_PWC         (RTC + 0x84U)
#define RTC_WDTCONFIG0      (RTC + 0x8cU)
#define RTC_WDTCONFIG1      (RTC + 0x90U)
#define RTC_WDTFEED         (RTC + 0xa0U)
#define RTC_WDTWPROTECT     (RTC + 0xa4U)

#define RTC_STORE_VAL(v)  (((v) & 0xffffU) | (((v) & 0xffffU) << 16))
#define RTC_BBPLL_PD_BITS (PBL_BIT(6) | PBL_BIT(8) | PBL_BIT(10) | PBL_BIT(18))
#define RTC_BBPLL_PU_BITS (PBL_BIT(7) | PBL_BIT(9) | PBL_BIT(11))
#define RTC_XTL_FORCE_PU  PBL_BIT(13)

#define RTC_TIME_UPDATE       PBL_BIT(31)
#define RTC_TIME_VALID        PBL_BIT(30)
#define RTC_TIME_HI_MASK      0x0000ffffU
#define RTC_STATE0_SLEEP_EN   PBL_BIT(31)
#define RTC_WAKEUP_ENA_MASK   PBL_GENMASK(21, 11)
#define RTC_WAKEUP_CAUSE_MASK PBL_GENMASK(10, 0)
#define RTC_TRIG_GPIO         PBL_BIT(2)
#define RTC_TRIG_TIMER        PBL_BIT(3)
#define RTC_TRIG_BT           PBL_BIT(10)

#define RTC_INT_SLP_WAKEUP PBL_BIT(0)
#define RTC_INT_SLP_REJECT PBL_BIT(1)
#define RTC_INT_TIME_VALID PBL_BIT(4)

#define RTC_DEEP_SLP_REJECT_EN  PBL_BIT(27)
#define RTC_LIGHT_SLP_REJECT_EN PBL_BIT(26)
#define RTC_GPIO_REJECT_EN      PBL_BIT(24)

#define RTC_CK8M_FORCE_PU PBL_BIT(26)
#define RTC_SDIO_FORCE    PBL_BIT(22)
#define RTC_SDIO_PD_EN    PBL_BIT(21)

#define RTC_DBG_ATTEN_MASK    PBL_GENMASK(25, 24)
#define RTC_DBG_ATTEN_NODROP  0U
#define RTC_DBG_ATTEN_DEFAULT 3U

#define RTC_DBIAS_WAK_MASK     PBL_GENMASK(27, 25)
#define RTC_DBIAS_SLP_MASK     PBL_GENMASK(24, 22)
#define RTC_DIG_DBIAS_WAK_MASK PBL_GENMASK(13, 11)
#define RTC_DIG_DBIAS_SLP_MASK PBL_GENMASK(10, 8)
#define DBIAS_0V90             0U
#define DIG_DBIAS_2M           2U // 1.00 V
#define DIG_DBIAS_80M          4U // 1.10 V

#define RTC_PWC_PD_EN           PBL_BIT(20)
#define RTC_PWC_MEM_PD_EN       (PBL_BIT(17) | PBL_BIT(14))
#define RTC_PWC_MEM_FORCE_PU    (PBL_BIT(16) | PBL_BIT(13))
#define RTC_PWC_MEM_FORCE_LPU   (PBL_BIT(11) | PBL_BIT(8))
#define RTC_PWC_MEM_FOLW_CPU    (PBL_BIT(9) | PBL_BIT(6))
#define RTC_PWC_MEM_FORCE_NOISO (PBL_BIT(2) | PBL_BIT(0))

#define RTC_DIG_PWC_DG_WRAP_PD_EN     PBL_BIT(31)
#define RTC_DIG_PWC_WIFI_PD_EN        PBL_BIT(30)
#define RTC_DIG_PWC_CPU_ROM_RAM_PD_EN PBL_GENMASK(29, 24)
#define RTC_DIG_PWC_LSLP_MEM_FORCE_PU PBL_BIT(4)

#define RTC_TIMER1_PLL_WAIT_MASK  PBL_GENMASK(31, 24)
#define RTC_TIMER1_XTL_WAIT_MASK  PBL_GENMASK(23, 14)
#define RTC_TIMER1_CK8M_WAIT_MASK PBL_GENMASK(13, 6)
#define RTC_TIMER3_LIGHT_SLEEP    ((1U << 25) | (1U << 16) | (1U << 9) | 1U)
#define RTC_TIMER4_LIGHT_SLEEP    ((1U << 25) | (1U << 16) | (1U << 9) | 1U)
#define RTC_TIMER5_LIGHT_SLEEP    ((1U << 25) | (1U << 16) | (128U << 8))

#define RTC_WDT_WKEY           0x50d83aa1U
#define RTC_WDT_EN             PBL_BIT(31)
#define RTC_WDT_STG0_RESET_RTC (4U << 28)
#define RTC_WDT_CPU_RST_LEN    (7U << 14)
#define RTC_WDT_SYS_RST_LEN    (7U << 11)
#define RTC_WDT_PROCPU_RST_EN  PBL_BIT(9)
#define RTC_WDT_FEED_BIT       PBL_BIT(31)

#define TIMG0_RTCCALICFG         (TIMG0 + 0x68U)
#define TIMG0_RTCCALICFG1        (TIMG0 + 0x6cU)
#define TIMG_RTC_CALI_START      PBL_BIT(31)
#define TIMG_RTC_CALI_MAX_MASK   PBL_GENMASK(30, 16)
#define TIMG_RTC_CALI_RDY        PBL_BIT(15)
#define TIMG_RTC_CALI_CLK_SEL_M  PBL_GENMASK(14, 13)
#define TIMG_RTC_CALI_CYCLING    PBL_BIT(12)
#define TIMG_RTC_CALI_VALUE_MASK PBL_GENMASK(31, 7)

#define ROM_DELAY_US        ((void (*)(uint32_t))0x40008534U)
#define ROM_UPDATE_CPU_FREQ ((void (*)(uint32_t))0x40008550U)
#define ROM_CACHE_DISABLE   ((void (*)(unsigned))0x40009ab8U)
#define ROM_CACHE_ENABLE    ((void (*)(unsigned))0x40009a84U)

#define BOOT_HOLD_US      5000000U
#define UART_HOLD_US      10000000U
#define MIN_SLEEP_US      2500U
#define BT_WAKE_MARGIN_US 2000U

#ifdef CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP
#define RTC_SLOW_HZ_APPROX       150000U
#define CAL_CYCLES               512U
#define CAL_PERIOD_MS            30000U
#define RTC_WDT_S                15U
#define LSLEEP_MIN_US            10000U
#define LSLEEP_MAX_US            10000000U
#define LSLEEP_OVERHEAD_US       800U
#define LSLEEP_FLASH_READY_US    2000U
#define LSLEEP_FLASH_MIN_US      15000U
#define LSLEEP_FLASH_OVERHEAD_US (LSLEEP_OVERHEAD_US + LSLEEP_FLASH_READY_US)
#define LSLEEP_BT_MARGIN_US      3500U
#define LSLEEP_MIN_RTC_TICKS     128U
#define LSLEEP_XTL_WAIT_US       1000U
#define LSLEEP_WAIT_CYCLES_40M   (40000000U / 10U) // 100 ms timeout if SLEEP_EN does not stall
#endif

enum uart_rx_wake_mode {
  UART_RX_WAKE_NONE = 0,
  UART_RX_WAKE_FALLING = 1,
  UART_RX_WAKE_RISING = 2,
};

static volatile bool s_in_xtal_2m;
static volatile bool s_bt_enabled;
static bool s_uart_tx_parked;
static uint8_t s_uart_rx_wake_mode;
static uint64_t s_bt_wake_us = UINT64_MAX;
static uint64_t s_uart_hold_until_us;

static uint32_t s_sleeps;
static uint32_t s_skip_boot;
static uint32_t s_skip_uart;
static uint32_t s_skip_bt;
static uint32_t s_skip_short;
static uint32_t s_uart_wakes;
static uint64_t s_xtal2m_us;

#ifdef CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP
static volatile uint32_t s_slow_period;
static volatile bool s_lsleep_enabled = true;
// Off by default: VDD_SDIO also powers GPIO9/10 (SSD1681 RESET/DC on Watchy v1.0).
static volatile bool s_lsleep_flash_pd = false;
static uint32_t s_saved_pins[ESP32C3_GPIO_NUM_PINS];
static uint64_t s_wake_pin_mask;

static uint32_t s_lsleep_sleeps;
static uint32_t s_lsleep_rejects;
static uint32_t s_lsleep_timeouts;
static uint32_t s_lsleep_skip_boot;
static uint32_t s_lsleep_skip_uart;
static uint32_t s_lsleep_skip_uncal;
static uint32_t s_lsleep_skip_wdt;
static uint32_t s_lsleep_skip_irq;
static uint32_t s_lsleep_skip_short;
static uint32_t s_lsleep_last_cause;
static uint64_t s_lsleep_us;
#endif

// Raw IRAM-safe RMW; callers run with interrupts locked at INTLEVEL=3.
static PBL_ALWAYS_INLINE void prv_rmw(uintptr_t addr, uint32_t clear, uint32_t set) {
  pbl_writel((pbl_readl(addr) & ~clear) | set, addr);
}

static PBL_SECTION_RAM void prv_uart_tx_park(void) {
  if (!s_uart_tx_parked) {
    pbl_writel(PBL_BIT(1), GPIO + ESP32C3_GPIO_ENABLE_W1TC_OFFSET);
    prv_rmw(IO_MUX_U0TXD, IO_MUX_MCU_SEL_MASK | IO_MUX_FUN_PU | IO_MUX_FUN_PD,
            PBL_FIELD_PREP(IO_MUX_MCU_SEL_MASK, IO_MUX_FUNC_GPIO));
    s_uart_tx_parked = true;
  }
}

static PBL_SECTION_RAM void prv_uart_tx_unpark(void) {
  if (s_uart_tx_parked) {
    prv_rmw(IO_MUX_U0TXD, IO_MUX_MCU_SEL_MASK, 0U);
    s_uart_tx_parked = false;
  }
}

static inline bool prv_u0rxd_high(void) {
  return (pbl_readl(GPIO + ESP32C3_GPIO_IN_OFFSET) & PBL_BIT(3)) != 0U;
}

static PBL_SECTION_RAM void prv_clock_to_40m_no_bbpll(bool update_lact) {
  // Step 80 MHz PLL -> 40 MHz XTAL (div 1), then power down BBPLL and analog I2C.
  prv_rmw(SYSCON + 0x00U, 0x3ffU, 0U);
  pbl_writel(40U - 1U, SYSCON + 0x04U);
  const uint32_t clk_xtal = pbl_readl(RTC_CLK_CONF) & ~(3U << 27);
  if (update_lact) {
    const uint32_t lact_40 = esp32_timer_prep_apb_cfg(40U);
    pbl_writel(clk_xtal, RTC_CLK_CONF);
    pbl_writel(lact_40, ESP32_LACT_CONFIG_REG);
  } else {
    pbl_writel(clk_xtal, RTC_CLK_CONF);
  }
  ROM_UPDATE_CPU_FREQ(40U);
  ROM_DELAY_US(15U);

  prv_rmw(RTC_OPTIONS0, RTC_BBPLL_PU_BITS, RTC_BBPLL_PD_BITS);
}

static PBL_SECTION_RAM void prv_clock_to_2m(void) {
  prv_clock_to_40m_no_bbpll(true);

  // Step 40 MHz XTAL -> 2 MHz (div 20) with back-to-back LACT update, then 1.00 V.
  const uint32_t sys_2m = (pbl_readl(SYSCON + 0x00U) & ~0x3ffU) | (20U - 1U);
  const uint32_t lact_2 = esp32_timer_prep_apb_cfg(2U);
  pbl_writel(sys_2m, SYSCON + 0x00U);
  pbl_writel(lact_2, ESP32_LACT_CONFIG_REG);
  pbl_writel(2U - 1U, SYSCON + 0x04U);
  ROM_UPDATE_CPU_FREQ(2U);
  pbl_writel(RTC_STORE_VAL((2U * 1000000U) >> 12), RTC + 0xb4U);
  prv_rmw(RTC_REG, RTC_DIG_DBIAS_WAK_MASK, PBL_FIELD_PREP(RTC_DIG_DBIAS_WAK_MASK, DIG_DBIAS_2M));
}

PBL_SECTION_RAM void esp32_idle_wake_80mhz(void) {
  if (!s_in_xtal_2m) {
    return;
  }

  // Raise core voltage before stepping frequency up.
  prv_rmw(RTC_REG, RTC_DIG_DBIAS_WAK_MASK, PBL_FIELD_PREP(RTC_DIG_DBIAS_WAK_MASK, DIG_DBIAS_80M));
  ROM_DELAY_US(5U);

  // Step 2 MHz -> 40 MHz XTAL (update LACT divider first so LACT never runs at 20x).
  const uint32_t lact_40 = esp32_timer_prep_apb_cfg(40U);
  const uint32_t sys_40m = pbl_readl(SYSCON + 0x00U) & ~0x3ffU;
  pbl_writel(lact_40, ESP32_LACT_CONFIG_REG);
  pbl_writel(sys_40m, SYSCON + 0x00U);
  pbl_writel(40U - 1U, SYSCON + 0x04U);
  ROM_UPDATE_CPU_FREQ(40U);
  esp32_clock_enable_pll(true);

  const uint8_t wake_mode = s_uart_rx_wake_mode;
  bool rx_edge = false;
  if (wake_mode != UART_RX_WAKE_NONE) {
    // Disarm first, then inspect and clear raw GPIO_STATUS to avoid an edge race.
    prv_rmw(GPIO + ESP32C3_GPIO_PIN_OFFSET(3), GPIO_PIN_INT_ENA_MASK | GPIO_PIN_INT_TYPE_MASK, 0U);
    rx_edge = (pbl_readl(GPIO + GPIO_STATUS_OFFSET) & PBL_BIT(3)) != 0U;
    pbl_writel(PBL_BIT(3), GPIO + ESP32C3_GPIO_STATUS_W1TC_OFFSET);
    s_uart_rx_wake_mode = UART_RX_WAKE_NONE;
  }

  // Sample U0RXD while U0TXD is still parked high-Z: USB/CP2104 holds U0RXD high
  // (or hits a stop bit within one 115200-baud byte), whereas unplugged USB stays low.
  bool usb_high = prv_u0rxd_high();
  if (!usb_high && rx_edge && wake_mode == UART_RX_WAKE_FALLING) {
    for (uint32_t i = 0U; i < 100U; i++) {
      ROM_DELAY_US(1U);
      if (prv_u0rxd_high()) {
        usb_high = true;
        break;
      }
    }
  }

  if (usb_high) {
    prv_uart_tx_unpark();
    if (rx_edge) {
      s_uart_hold_until_us = esp32_timer_now_us() + UART_HOLD_US;
      s_uart_wakes++;
    }
  }

  s_in_xtal_2m = false;
}

void esp32_idle_note_uart_rx(void) {
  if (prv_u0rxd_high()) {
    prv_uart_tx_unpark();
    s_uart_hold_until_us = esp32_timer_now_us() + UART_HOLD_US;
  }
}

void esp32_idle_bt_set_enabled(bool enabled) {
  s_bt_enabled = enabled;
}

void esp32_idle_bt_set_sleep_us(uint32_t sleep_us) {
  uint32_t margin;
#ifdef CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP
  if (s_lsleep_enabled) {
    // Allow 0.5% RC drift plus PLL/flash wake overhead before the BT anchor.
    margin = sleep_us / 200U;
    if (margin < LSLEEP_BT_MARGIN_US) {
      margin = LSLEEP_BT_MARGIN_US;
    }
  } else
#endif
  {
    margin = sleep_us / 500U;
    if (margin < BT_WAKE_MARGIN_US) {
      margin = BT_WAKE_MARGIN_US;
    }
  }

  pbl_irq_lock();
  const uint64_t now = esp32_timer_now_us();
  s_bt_wake_us = (sleep_us > margin + MIN_SLEEP_US) ? (now + (sleep_us - margin)) : now;
  pbl_irq_unlock();
}

void esp32_idle_bt_clear_sleep(void) {
  pbl_irq_lock();
  s_bt_wake_us = UINT64_MAX;
  pbl_irq_unlock();
}

static void prv_enter_wfi(void) {
  if (s_uart_tx_parked && prv_u0rxd_high()) {
    prv_uart_tx_unpark();
  }
  pbl_cpu_idle();
}

static PBL_SECTION_RAM void prv_enter_xtal_2m(void) {
  if (s_uart_tx_parked && prv_u0rxd_high()) {
    prv_uart_tx_unpark();
  }

  const uint64_t now = esp32_timer_now_us();
  if (now < BOOT_HOLD_US) {
    s_skip_boot++;
    pbl_cpu_idle();
    return;
  }

  const uint32_t uart_status = pbl_readl(UART0_STATUS);
  if (now < s_uart_hold_until_us || (uart_status & (UART_TX_ACTIVE_M | UART_RXFIFO_CNT_M)) != 0U) {
    s_skip_uart++;
    pbl_cpu_idle();
    return;
  }

  const uint64_t bt_wake = s_bt_wake_us;
  const uint64_t cur_alarm = esp32_timer_alarm_get_us();
  if (bt_wake != UINT64_MAX && bt_wake <= now + MIN_SLEEP_US) {
    s_skip_bt++;
    pbl_cpu_idle();
    return;
  }
  if (cur_alarm != UINT64_MAX && cur_alarm <= now + MIN_SLEEP_US) {
    s_skip_short++;
    pbl_cpu_idle();
    return;
  }
  if (bt_wake < cur_alarm && !esp32_timer_alarm_set_us(bt_wake)) {
    // cur_alarm was already overwritten; return so timekeeping_idle_end() reprograms LACT.
    s_skip_bt++;
    return;
  }

  // Arm GPIO3 on the opposite edge: falling wakes on console RX, rising wakes on USB hotplug.
  const bool rx_high = prv_u0rxd_high();
  const uint32_t int_type = rx_high ? GPIO_INT_TYPE_FALLING : GPIO_INT_TYPE_RISING;
  pbl_writel(PBL_BIT(3), GPIO + ESP32C3_GPIO_STATUS_W1TC_OFFSET);
  prv_rmw(GPIO + ESP32C3_GPIO_PIN_OFFSET(3), GPIO_PIN_INT_TYPE_MASK | GPIO_PIN_INT_ENA_MASK,
          PBL_FIELD_PREP(GPIO_PIN_INT_TYPE_MASK, int_type) |
              PBL_FIELD_PREP(GPIO_PIN_INT_ENA_MASK, GPIO_PIN_INT_ENA_CPU));
  if (prv_u0rxd_high() != rx_high) {
    prv_rmw(GPIO + ESP32C3_GPIO_PIN_OFFSET(3), GPIO_PIN_INT_ENA_MASK | GPIO_PIN_INT_TYPE_MASK, 0U);
    pbl_writel(PBL_BIT(3), GPIO + ESP32C3_GPIO_STATUS_W1TC_OFFSET);
    if (!rx_high) {
      prv_uart_tx_unpark();
    }
    s_skip_uart++;
    pbl_cpu_idle();
    return;
  }
  s_uart_rx_wake_mode = rx_high ? UART_RX_WAKE_FALLING : UART_RX_WAKE_RISING;

  prv_uart_tx_park();
  const uint64_t enter_us = esp32_timer_now_us();
  prv_clock_to_2m();
  s_in_xtal_2m = true;
  s_sleeps++;

  pbl_cpu_idle();

  // xtensa_irq_dispatch() normally already restored 80 MHz; call again as a failsafe.
  esp32_idle_wake_80mhz();
  s_xtal2m_us += esp32_timer_now_us() - enter_us;
}

#ifdef CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP
static PBL_ALWAYS_INLINE uint32_t prv_ccount(void) {
  uint32_t c;
  __asm volatile("rsr.ccount %0" : "=a"(c));
  return c;
}

static PBL_ALWAYS_INLINE bool prv_irq_pending(void) {
  uint32_t intr;
  uint32_t ena;
  __asm volatile("rsr.interrupt %0\n\trsr.intenable %1" : "=a"(intr), "=a"(ena));
  return (intr & ena) != 0U;
}

static PBL_SECTION_RAM uint64_t prv_rtc_now(void) {
  pbl_writel(pbl_readl(RTC_TIME_UPDATE_REG) | RTC_TIME_UPDATE, RTC_TIME_UPDATE_REG);
  for (uint32_t i = 0U; i < 1000U; i++) {
    if ((pbl_readl(RTC_TIME_UPDATE_REG) & RTC_TIME_VALID) != 0U) {
      break;
    }
    ROM_DELAY_US(1U);
  }
  pbl_writel(RTC_INT_TIME_VALID, RTC_INT_CLR);
  const uint32_t lo = pbl_readl(RTC_TIME0);
  const uint32_t hi = pbl_readl(RTC_TIME1) & RTC_TIME_HI_MASK;
  return ((uint64_t)hi << 32) | lo;
}

static bool prv_rtc_wdt_armed(void) {
  return (pbl_readl(RTC_WDTCONFIG0) & RTC_WDT_EN) != 0U;
}

static void prv_rtc_wdt_write(uint32_t cfg0, uint32_t cfg1) {
  pbl_writel(RTC_WDT_WKEY, RTC_WDTWPROTECT);
  pbl_writel(0U, RTC_WDTCONFIG0);
  pbl_writel(cfg1, RTC_WDTCONFIG1);
  pbl_writel(RTC_WDT_FEED_BIT, RTC_WDTFEED);
  pbl_writel(cfg0, RTC_WDTCONFIG0);
  pbl_writel(0U, RTC_WDTWPROTECT);
}

static void prv_rtc_wdt_arm(void) {
  prv_rtc_wdt_write(RTC_WDT_EN | RTC_WDT_STG0_RESET_RTC | RTC_WDT_CPU_RST_LEN |
                        RTC_WDT_SYS_RST_LEN | RTC_WDT_PROCPU_RST_EN,
                    RTC_WDT_S * RTC_SLOW_HZ_APPROX);
}

static void prv_pins_wake(bool *rx_high_out) {
  pbl_writel(PBL_BIT(3), GPIO + ESP32C3_GPIO_STATUS_W1TC_OFFSET);
  const uint32_t in0 = pbl_readl(GPIO + ESP32C3_GPIO_IN_OFFSET);
  const uint32_t in1 = pbl_readl(GPIO + ESP32C3_GPIO_IN1_OFFSET);

  *rx_high_out = (in0 & PBL_BIT(3)) != 0U;
  s_wake_pin_mask = 0U;

  for (uint32_t pin = 0U; pin < ESP32C3_GPIO_NUM_PINS; pin++) {
    if (!esp32_gpio_pad_available(pin) || pin == 1U) {
      continue;
    }

    const uintptr_t reg = GPIO + ESP32C3_GPIO_PIN_OFFSET(pin);
    const uint32_t val = pbl_readl(reg);
    const bool high =
        (pin < 32U) ? ((in0 & PBL_BIT(pin)) != 0U) : ((in1 & PBL_BIT(pin - 32U)) != 0U);
    uint32_t wake_type = 0U;

    if (pin == 3U) {
      wake_type = high ? GPIO_INT_TYPE_LOW : GPIO_INT_TYPE_HIGH;
    } else if (PBL_FIELD_GET(GPIO_PIN_INT_ENA_MASK, val) != 0U) {
      switch (PBL_FIELD_GET(GPIO_PIN_INT_TYPE_MASK, val)) {
        case GPIO_INT_TYPE_ANY:
          wake_type = high ? GPIO_INT_TYPE_LOW : GPIO_INT_TYPE_HIGH;
          break;
        case GPIO_INT_TYPE_RISING:
          if (!high) {
            wake_type = GPIO_INT_TYPE_HIGH;
          }
          break;
        case GPIO_INT_TYPE_FALLING:
          if (high) {
            wake_type = GPIO_INT_TYPE_LOW;
          }
          break;
        case GPIO_INT_TYPE_LOW:
          wake_type = GPIO_INT_TYPE_LOW;
          break;
        case GPIO_INT_TYPE_HIGH:
          wake_type = GPIO_INT_TYPE_HIGH;
          break;
        default:
          break;
      }
    }

    if (wake_type != 0U) {
      s_saved_pins[pin] = val;
      s_wake_pin_mask |= (1ULL << pin);
      pbl_writel((val & ~GPIO_PIN_INT_TYPE_MASK) |
                     PBL_FIELD_PREP(GPIO_PIN_INT_TYPE_MASK, wake_type) | GPIO_PIN_WAKEUP_ENABLE,
                 reg);
    }
  }
}

static bool prv_pins_restore(void) {
  uint64_t mask = s_wake_pin_mask;

  while (mask != 0U) {
    const uint32_t pin = (uint32_t)__builtin_ctzll(mask);

    pbl_writel(s_saved_pins[pin], GPIO + ESP32C3_GPIO_PIN_OFFSET(pin));
    mask &= mask - 1U;
  }
  s_wake_pin_mask = 0U;
  const bool rx_status = (pbl_readl(GPIO + GPIO_STATUS_OFFSET) & PBL_BIT(3)) != 0U;
  pbl_writel(PBL_BIT(3), GPIO + ESP32C3_GPIO_STATUS_W1TC_OFFSET);
  return rx_status;
}

// Runs strictly from IRAM with flash cache disabled and interrupts masked.
// Returns: 1 = slept and woke, 0 = rejected by hardware, -1 = timed out, -2 = IRQ pending.
static PBL_SECTION_RAM __attribute__((noinline)) int prv_light_sleep_iram(
    uint64_t sleep_rtc_ticks, uint32_t slow_period, uint32_t xtl_wait, bool bt_enabled,
    bool do_flash_pd, uint32_t *cause_out, uint64_t *slept_us_out) {
  const uint64_t rtc_start = prv_rtc_now();
  const uint64_t lact_start = esp32_timer_suspend_ticks();

  // LACT is now paused and cleared; abort cleanly if any other IRQ or GPIO edge is pending.
  if (prv_irq_pending() || (pbl_readl(GPIO + ESP32C3_GPIO_PCPU_INT_OFFSET) |
                            pbl_readl(GPIO + ESP32C3_GPIO_PCPU_INT1_OFFSET)) != 0U) {
    esp32_timer_resume_ticks(lact_start, 80U);
    return -2;
  }

  prv_clock_to_40m_no_bbpll(false);

  const uint64_t rtc_wake = (rtc_start + sleep_rtc_ticks) & ESP32_IDLE_RTC_MASK;

  pbl_writel((uint32_t)rtc_wake, RTC_SLP_TIMER0);
  pbl_writel((uint32_t)(rtc_wake >> 32) & RTC_TIME_HI_MASK, RTC_SLP_TIMER1);

  prv_rmw(RTC_TIMER1,
          RTC_TIMER1_PLL_WAIT_MASK | RTC_TIMER1_XTL_WAIT_MASK | RTC_TIMER1_CK8M_WAIT_MASK,
          PBL_FIELD_PREP(RTC_TIMER1_PLL_WAIT_MASK, 1U) |
              PBL_FIELD_PREP(RTC_TIMER1_XTL_WAIT_MASK, xtl_wait) |
              PBL_FIELD_PREP(RTC_TIMER1_CK8M_WAIT_MASK, 4U));

  if (bt_enabled) {
    prv_rmw(RTC_OPTIONS0, 0U, RTC_XTL_FORCE_PU);
  } else {
    prv_rmw(RTC_OPTIONS0, RTC_XTL_FORCE_PU, 0U);
  }
  prv_rmw(RTC_CLK_CONF, RTC_CK8M_FORCE_PU, 0U);

  const uint32_t orig_sdio = pbl_readl(RTC_SDIO_CONF);
  if (do_flash_pd) {
    pbl_writel((orig_sdio & ~RTC_SDIO_FORCE) | RTC_SDIO_PD_EN, RTC_SDIO_CONF);
  } else {
    pbl_writel(orig_sdio & ~RTC_SDIO_PD_EN, RTC_SDIO_CONF);
  }

  prv_rmw(RTC_REG, RTC_DIG_DBIAS_WAK_MASK, PBL_FIELD_PREP(RTC_DIG_DBIAS_WAK_MASK, DIG_DBIAS_80M));
  prv_rmw(RTC_BIAS_CONF, RTC_DBG_ATTEN_MASK,
          PBL_FIELD_PREP(RTC_DBG_ATTEN_MASK, RTC_DBG_ATTEN_NODROP));

  const uint32_t wake_ena = RTC_TRIG_TIMER | RTC_TRIG_GPIO | (bt_enabled ? RTC_TRIG_BT : 0U);
  prv_rmw(RTC_WAKEUP_STATE, RTC_WAKEUP_ENA_MASK, PBL_FIELD_PREP(RTC_WAKEUP_ENA_MASK, wake_ena));
  pbl_writel(RTC_DEEP_SLP_REJECT_EN | RTC_LIGHT_SLP_REJECT_EN | RTC_GPIO_REJECT_EN,
             RTC_SLP_REJECT_CONF);
  pbl_writel(RTC_INT_SLP_WAKEUP | RTC_INT_SLP_REJECT, RTC_INT_CLR);

  ROM_CACHE_DISABLE(0U);

  pbl_writel(pbl_readl(RTC_STATE0) | RTC_STATE0_SLEEP_EN, RTC_STATE0);

  const uint32_t start_cc = prv_ccount();
  uint32_t raw = 0U;
  bool timed_out = false;
  while (true) {
    raw = pbl_readl(RTC_INT_RAW);
    if ((raw & (RTC_INT_SLP_WAKEUP | RTC_INT_SLP_REJECT)) != 0U) {
      break;
    }
    if ((prv_ccount() - start_cc) >= LSLEEP_WAIT_CYCLES_40M) {
      timed_out = true;
      break;
    }
  }

  pbl_writel(pbl_readl(RTC_STATE0) & ~RTC_STATE0_SLEEP_EN, RTC_STATE0);
  pbl_writel(RTC_INT_SLP_WAKEUP | RTC_INT_SLP_REJECT, RTC_INT_CLR);
  prv_rmw(RTC_WAKEUP_STATE, RTC_WAKEUP_ENA_MASK, 0U);
  prv_rmw(RTC_BIAS_CONF, RTC_DBG_ATTEN_MASK,
          PBL_FIELD_PREP(RTC_DBG_ATTEN_MASK, RTC_DBG_ATTEN_DEFAULT));
  if ((orig_sdio & RTC_SDIO_FORCE) != 0U) {
    pbl_writel(orig_sdio, RTC_SDIO_CONF);
  } else {
    pbl_writel(orig_sdio & ~RTC_SDIO_PD_EN, RTC_SDIO_CONF);
  }

  const bool woke =
      !timed_out && ((raw & RTC_INT_SLP_WAKEUP) != 0U) && ((raw & RTC_INT_SLP_REJECT) == 0U);
  if (woke) {
    *cause_out = pbl_readl(RTC_WAKEUP_STATE) & RTC_WAKEUP_CAUSE_MASK;
  }

  // Restore 80 MHz PLL in IRAM (~210 us), then finish flash power-on wait before enabling cache.
  esp32_clock_enable_pll(true);
  if (woke && do_flash_pd) {
    ROM_DELAY_US(LSLEEP_FLASH_READY_US);
  }
  ROM_CACHE_ENABLE(0U);
  __asm volatile("memw\n\tisync" ::: "memory");

  const uint64_t rtc_end = prv_rtc_now();
  const uint64_t slept_ticks = esp32_idle_rtc_to_lact(rtc_start, rtc_end, slow_period);
  esp32_timer_resume_ticks(lact_start + slept_ticks, 80U);
  *slept_us_out = slept_ticks * ESP32_LACT_US_PER_TICK;

  if (timed_out) {
    return -1;
  }
  return woke ? 1 : 0;
}

static void prv_enter_light_sleep(void) {
  if (s_uart_tx_parked && prv_u0rxd_high()) {
    prv_uart_tx_unpark();
  }

  if (!s_lsleep_enabled) {
    prv_enter_xtal_2m();
    return;
  }

  const uint64_t now = esp32_timer_now_us();
  if (now < BOOT_HOLD_US) {
    s_lsleep_skip_boot++;
    prv_enter_xtal_2m();
    return;
  }

  const uint32_t uart_status = pbl_readl(UART0_STATUS);
  if (now < s_uart_hold_until_us || (uart_status & (UART_TX_ACTIVE_M | UART_RXFIFO_CNT_M)) != 0U) {
    s_lsleep_skip_uart++;
    pbl_cpu_idle();
    return;
  }

  const uint32_t period = s_slow_period;
  if (period == 0U) {
    s_lsleep_skip_uncal++;
    prv_enter_xtal_2m();
    return;
  }

  if (prv_rtc_wdt_armed()) {
    s_lsleep_skip_wdt++;
    prv_enter_xtal_2m();
    return;
  }

  if (prv_irq_pending() || (pbl_readl(GPIO + ESP32C3_GPIO_PCPU_INT_OFFSET) |
                            pbl_readl(GPIO + ESP32C3_GPIO_PCPU_INT1_OFFSET)) != 0U) {
    s_lsleep_skip_irq++;
    return;
  }

  const uint64_t cur_alarm = esp32_timer_alarm_get_us();
  const uint64_t bt_wake = s_bt_wake_us;
  bool do_flash_pd = s_lsleep_flash_pd;
  uint32_t sleep_us = esp32_idle_sleep_window_us(
      now, cur_alarm, bt_wake, do_flash_pd ? LSLEEP_FLASH_MIN_US : LSLEEP_MIN_US, LSLEEP_MAX_US,
      do_flash_pd ? LSLEEP_FLASH_OVERHEAD_US : LSLEEP_OVERHEAD_US);
  if (sleep_us == 0U && do_flash_pd) {
    do_flash_pd = false;
    sleep_us = esp32_idle_sleep_window_us(now, cur_alarm, bt_wake, LSLEEP_MIN_US, LSLEEP_MAX_US,
                                          LSLEEP_OVERHEAD_US);
  }
  if (sleep_us == 0U) {
    s_lsleep_skip_short++;
    prv_enter_xtal_2m();
    return;
  }

  const uint64_t rtc_ticks = esp32_idle_us_to_rtc(sleep_us, period);
  if (rtc_ticks <= LSLEEP_MIN_RTC_TICKS) {
    s_lsleep_skip_short++;
    prv_enter_xtal_2m();
    return;
  }

  const bool bt_enabled = s_bt_enabled;
  uint32_t xtl_wait = bt_enabled ? 1U : (uint32_t)esp32_idle_us_to_rtc(LSLEEP_XTL_WAIT_US, period);
  if (xtl_wait == 0U) {
    xtl_wait = 1U;
  } else if (xtl_wait > 0x3ffU) {
    xtl_wait = 0x3ffU;
  }

  bool rx_high_before = false;
  prv_pins_wake(&rx_high_before);
  if (prv_irq_pending() || (pbl_readl(GPIO + ESP32C3_GPIO_PCPU_INT_OFFSET) |
                            pbl_readl(GPIO + ESP32C3_GPIO_PCPU_INT1_OFFSET)) != 0U) {
    (void)prv_pins_restore();
    s_lsleep_skip_irq++;
    return;
  }

  prv_uart_tx_park();
  prv_rtc_wdt_arm();

  uint32_t cause = 0U;
  uint64_t slept_us = 0U;
  const int res =
      prv_light_sleep_iram(rtc_ticks, period, xtl_wait, bt_enabled, do_flash_pd, &cause, &slept_us);

  prv_rtc_wdt_write(0U, 0U);
  const bool rx_status = prv_pins_restore();

  if (res > 0) {
    s_lsleep_sleeps++;
    s_lsleep_last_cause = cause;
    s_lsleep_us += slept_us;
  } else if (res == 0) {
    s_lsleep_rejects++;
  } else if (res == -2) {
    s_lsleep_skip_irq++;
  } else {
    s_lsleep_timeouts++;
  }

  const uint32_t pending_gpio = pbl_readl(GPIO + ESP32C3_GPIO_PCPU_INT_OFFSET) |
                                pbl_readl(GPIO + ESP32C3_GPIO_PCPU_INT1_OFFSET);
  bool usb_high = prv_u0rxd_high();
  bool rx_woke = false;
  if (rx_high_before) {
    if (!usb_high) {
      rx_woke = true;
      for (uint32_t i = 0U; i < 100U; i++) {
        ROM_DELAY_US(1U);
        if (prv_u0rxd_high()) {
          usb_high = true;
          break;
        }
      }
    } else if (rx_status ||
               (pending_gpio == 0U && (res == 0 || (res > 0 && (cause & RTC_TRIG_GPIO) != 0U)))) {
      rx_woke = true;
    }
  } else if (usb_high) {
    rx_woke = true;
  }

  if (usb_high) {
    prv_uart_tx_unpark();
    if (rx_woke) {
      s_uart_hold_until_us = esp32_timer_now_us() + UART_HOLD_US;
      s_uart_wakes++;
    }
  }
}

static uint32_t prv_cal_xtal_cycles(void) {
  uint32_t cycles = 0U;

  pbl_modifyl(TIMG_RTC_CALI_CLK_SEL_M | TIMG_RTC_CALI_CYCLING | TIMG_RTC_CALI_MAX_MASK |
                  TIMG_RTC_CALI_START,
              PBL_FIELD_PREP(TIMG_RTC_CALI_MAX_MASK, CAL_CYCLES), TIMG0_RTCCALICFG);
  pbl_modifyl(0U, TIMG_RTC_CALI_START, TIMG0_RTCCALICFG);

  pbl_sleep_ms((CAL_CYCLES * 1000U) / RTC_SLOW_HZ_APPROX + 1U);
  if (PBL_POLL_SLEEP_MS((pbl_readl(TIMG0_RTCCALICFG) & TIMG_RTC_CALI_RDY) != 0U, 1U, 20U) == 0) {
    cycles = PBL_FIELD_GET(TIMG_RTC_CALI_VALUE_MASK, pbl_readl(TIMG0_RTCCALICFG1));
  }
  pbl_modifyl(TIMG_RTC_CALI_START, 0U, TIMG0_RTCCALICFG);

  return cycles;
}

static void prv_cal(struct pbl_work *work);
static PBL_DELAYED_WORK_DEFINE(s_cal, prv_cal);

static void prv_cal(struct pbl_work *work) {
  (void)work;

  pbl_idle_state_block(SOC_ESP32_IDLE_XTAL_2M);
  const uint32_t period = esp32_idle_cal_to_period(prv_cal_xtal_cycles(), CAL_CYCLES);
  pbl_idle_state_release(SOC_ESP32_IDLE_XTAL_2M);

  if (period != 0U) {
    s_slow_period = period;
  }
  (void)pbl_delayed_work_reschedule(&pbl_sys_workq, &s_cal, PBL_MSEC(CAL_PERIOD_MS));
}
#endif

const struct pbl_idle_state pbl_soc_idle_states[] = {
  [SOC_ESP32_IDLE_WFI] = {.name = "wfi", .min_ticks = 1, .exit_ticks = 0, .enter = prv_enter_wfi},
  [SOC_ESP32_IDLE_XTAL_2M] =
      {
        .name = "xtal2m",
        .min_ticks = PBL_US_TO_TICKS_CEIL(3000U),
        .exit_ticks = PBL_US_TO_TICKS_CEIL(500U),
        .enter = prv_enter_xtal_2m,
      },
#ifdef CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP
  [SOC_ESP32_IDLE_LIGHT_SLEEP] = {
    .name = "lightsleep",
    .min_ticks = PBL_US_TO_TICKS_CEIL(LSLEEP_MIN_US),
    .exit_ticks = PBL_US_TO_TICKS_CEIL(2500U),
    .enter = prv_enter_light_sleep,
  },
#endif
};
const size_t pbl_soc_num_idle_states = PBL_ARRAY_SIZE(pbl_soc_idle_states);

static int prv_init(const struct pbl_device *dev) {
  (void)dev;
  // Clear U0RXD internal pull-up so it does not leak into an unpowered CP2104.
  pbl_modifyl(IO_MUX_FUN_PU, 0U, IO_MUX_U0RXD);

#ifdef CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP
  // Static light-sleep settings (applied only while asleep).
  pbl_writel(RTC_TIMER3_LIGHT_SLEEP, RTC_TIMER3);
  pbl_writel(RTC_TIMER4_LIGHT_SLEEP, RTC_TIMER4);
  pbl_writel(RTC_TIMER5_LIGHT_SLEEP, RTC_TIMER5);
  pbl_modifyl(RTC_DIG_PWC_DG_WRAP_PD_EN | RTC_DIG_PWC_WIFI_PD_EN | RTC_DIG_PWC_CPU_ROM_RAM_PD_EN |
                  RTC_DIG_PWC_LSLP_MEM_FORCE_PU,
              0U, RTC_DIG_PWC);
  pbl_modifyl(DPORT_LSLP_MEM_PD_MASK, 0U, DPORT_MEM_PD_MASK);
  pbl_modifyl(RTC_PWC_PD_EN | RTC_PWC_MEM_PD_EN | RTC_PWC_MEM_FORCE_LPU | RTC_PWC_MEM_FOLW_CPU,
              RTC_PWC_MEM_FORCE_PU | RTC_PWC_MEM_FORCE_NOISO, RTC_PWC);
  pbl_modifyl(
      RTC_DBIAS_WAK_MASK | RTC_DBIAS_SLP_MASK | RTC_DIG_DBIAS_WAK_MASK | RTC_DIG_DBIAS_SLP_MASK,
      PBL_FIELD_PREP(RTC_DBIAS_WAK_MASK, DIG_DBIAS_80M) |
          PBL_FIELD_PREP(RTC_DBIAS_SLP_MASK, DBIAS_0V90) |
          PBL_FIELD_PREP(RTC_DIG_DBIAS_WAK_MASK, DIG_DBIAS_80M) |
          PBL_FIELD_PREP(RTC_DIG_DBIAS_SLP_MASK, DBIAS_0V90),
      RTC_REG);

  (void)pbl_delayed_work_reschedule(&pbl_sys_workq, &s_cal, PBL_NO_WAIT);
#endif

  return 0;
}

PBL_DEVICE_STATE_DEFINE(s_esp32_idle);
static const struct pbl_device s_esp32_idle =
    PBL_DEVICE_INIT(s_esp32_idle, "esp32-idle", prv_init, nullptr);
PBL_DEVICE_REGISTER(esp32_idle, &s_esp32_idle);

#ifdef CONFIG_SHELL
static int prv_cmd_xtal2m(const struct pbl_shell *sh, size_t argc, char **argv) {
  (void)argc;
  (void)argv;

  pbl_irq_lock();
  const uint32_t sleeps = s_sleeps;
  const uint64_t xtal2m_us = s_xtal2m_us;
  const uint32_t skip_boot = s_skip_boot;
  const uint32_t skip_uart = s_skip_uart;
  const uint32_t skip_bt = s_skip_bt;
  const uint32_t skip_short = s_skip_short;
  const uint32_t uart_wakes = s_uart_wakes;
  const bool parked = s_uart_tx_parked;
  const bool rx_high = prv_u0rxd_high();
  pbl_irq_unlock();

  const uint64_t up_us = esp32_timer_now_us();
  const uint32_t pct = up_us > 0U ? (uint32_t)((xtal2m_us * 100U) / up_us) : 0U;

  pbl_shell_print(sh, "sleeps %" PRIu32 " time %" PRIu32 " ms (%" PRIu32 "%%) u0rxd %u u0txd %s",
                  sleeps, (uint32_t)(xtal2m_us / 1000U), pct, rx_high ? 1U : 0U,
                  parked ? "parked" : "active");
  pbl_shell_print(sh,
                  "skips: boot %" PRIu32 " uart %" PRIu32 " bt %" PRIu32 " short %" PRIu32
                  " uart-wakes %" PRIu32,
                  skip_boot, skip_uart, skip_bt, skip_short, uart_wakes);
  return 0;
}

PBL_SHELL_SUBCMD_ADD(sub_sys, xtal2m, nullptr, "2 MHz XTAL idle DFS stats", prv_cmd_xtal2m, 1, 0);

#ifdef CONFIG_SOC_ESP32_IDLE_LIGHT_SLEEP
static int prv_cmd_lsleep(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (argc == 2U && strcmp(argv[1], "on") == 0) {
    s_lsleep_enabled = true;
  } else if (argc == 2U && strcmp(argv[1], "off") == 0) {
    s_lsleep_enabled = false;
  } else if (argc == 3U && strcmp(argv[1], "flash") == 0 && strcmp(argv[2], "on") == 0) {
    s_lsleep_flash_pd = true;
  } else if (argc == 3U && strcmp(argv[1], "flash") == 0 && strcmp(argv[2], "off") == 0) {
    s_lsleep_flash_pd = false;
  } else if (argc != 1U) {
    pbl_shell_print(sh, "usage: sys lsleep [on|off|flash on|flash off]");
    return -1;
  }

  pbl_irq_lock();
  const uint32_t sleeps = s_lsleep_sleeps;
  const uint32_t rejects = s_lsleep_rejects;
  const uint32_t timeouts = s_lsleep_timeouts;
  const uint32_t cause = s_lsleep_last_cause;
  const uint64_t lsleep_us = s_lsleep_us;
  const uint32_t skip_boot = s_lsleep_skip_boot;
  const uint32_t skip_uart = s_lsleep_skip_uart;
  const uint32_t skip_uncal = s_lsleep_skip_uncal;
  const uint32_t skip_wdt = s_lsleep_skip_wdt;
  const uint32_t skip_irq = s_lsleep_skip_irq;
  const uint32_t skip_short = s_lsleep_skip_short;
  const uint32_t period = s_slow_period;
  const bool en = s_lsleep_enabled;
  const bool fpd = s_lsleep_flash_pd;
  const bool bt = s_bt_enabled;
  pbl_irq_unlock();

  const uint64_t up_us = esp32_timer_now_us();
  const uint32_t pct = up_us > 0U ? (uint32_t)((lsleep_us * 100U) / up_us) : 0U;
  const uint32_t slow_hz =
      (period != 0U) ? (uint32_t)(((uint64_t)ESP32_IDLE_LACT_HZ << 16) / period) : 0U;

  pbl_shell_print(sh, "en %u flash-pd %u bt-xtal %u slow ~%" PRIu32 " Hz last-cause 0x%" PRIx32,
                  en ? 1U : 0U, fpd ? 1U : 0U, bt ? 1U : 0U, slow_hz, cause);
  pbl_shell_print(
      sh, "sleeps %" PRIu32 " time %" PRIu32 " ms (%" PRIu32 "%%) rej %" PRIu32 " to %" PRIu32,
      sleeps, (uint32_t)(lsleep_us / 1000U), pct, rejects, timeouts);
  pbl_shell_print(sh,
                  "skips: boot %" PRIu32 " uart %" PRIu32 " uncal %" PRIu32 " wdt %" PRIu32
                  " irq %" PRIu32 " short %" PRIu32,
                  skip_boot, skip_uart, skip_uncal, skip_wdt, skip_irq, skip_short);
  return 0;
}

PBL_SHELL_SUBCMD_ADD(sub_sys, lsleep, nullptr, "Hardware light sleep stats/control", prv_cmd_lsleep,
                     1, 2);
#endif
#endif
