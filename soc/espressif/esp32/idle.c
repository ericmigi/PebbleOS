/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "esp32_idle.h"
#include "esp32_timer.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>

#include <pbl/device.h>
#include <pbl/kernel/idle.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/section.h>
#include <pbl/kernel/time.h>
#include <pbl/soc/esp32/idle.h>
#include <pbl/util/bits.h>
#include <pbl/util/size.h>

#ifdef CONFIG_SHELL
#include <pbl/shell/shell.h>
#endif

#include <devicetree/regs.h>
#include <hardware/esp32c3_gpio.h>

/*
 * Idle DFS for classic ESP32 without a 32.768 kHz crystal: when Bluetooth is in
 * modem sleep (or disabled) and UART0 is idle, step CPU/APB from 80 MHz PLL
 * down to 2 MHz XTAL (40 MHz / 20), power down the 320 MHz BBPLL and internal
 * analog I2C, drop core voltage to 1.00 V (DIG_DBIAS_2M), and park GPIO1
 * (U0TXD) high-Z so it does not back-feed an unpowered CP2104 off USB.
 *
 * TIMG0 LACT's divider tracks APB (160 <-> 80 <-> 4) via back-to-back IRAM
 * stores so PebbleOS timekeeping stays at 500 kHz continuously. Any interrupt
 * wakes back to 80 MHz PLL at the top of xtensa_irq_dispatch() before any
 * peripheral or BT ISR runs.
 */

#define UART0  0x3ff40000U
#define GPIO   0x3ff44000U
#define RTC    0x3ff48000U
#define IO_MUX 0x3ff49000U
#define SYSCON 0x3ff66000U

#define GPIO_STATUS_OFFSET 0x0044U

#define UART0_STATUS      (UART0 + 0x1cU)
#define UART_RXFIFO_CNT_M 0x000000ffU
#define UART_TX_ACTIVE_M  (0x00ff0000U | 0x0f000000U)

#define IO_MUX_U0TXD (IO_MUX + 0x88U)
#define IO_MUX_U0RXD (IO_MUX + 0x84U)

#define RTC_STORE_VAL(v)  (((v) & 0xffffU) | (((v) & 0xffffU) << 16))
#define RTC_BBPLL_PD_BITS (PBL_BIT(6) | PBL_BIT(8) | PBL_BIT(10) | PBL_BIT(18))
#define RTC_BBPLL_PU_BITS (PBL_BIT(7) | PBL_BIT(9) | PBL_BIT(11))
#define DIG_DBIAS_2M      2U // 1.00 V
#define DIG_DBIAS_80M     4U // 1.10 V

#define ROM_DELAY_US        ((void (*)(uint32_t))0x40008534U)
#define ROM_UPDATE_CPU_FREQ ((void (*)(uint32_t))0x40008550U)

#define BOOT_HOLD_US      5000000U
#define UART_HOLD_US      10000000U
#define MIN_SLEEP_US      2500U
#define BT_WAKE_MARGIN_US 2000U

enum uart_rx_wake_mode {
  UART_RX_WAKE_NONE = 0,
  UART_RX_WAKE_FALLING = 1,
  UART_RX_WAKE_RISING = 2,
};

static volatile bool s_in_xtal_2m;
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

// Raw IRAM-safe RMW; callers run with interrupts locked at INTLEVEL=3.
static inline void prv_rmw(uintptr_t addr, uint32_t clear, uint32_t set) {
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

static PBL_SECTION_RAM void prv_clock_to_2m(void) {
  // Step 80 MHz PLL -> 40 MHz XTAL (div 1) with back-to-back LACT update.
  prv_rmw(SYSCON + 0x00U, 0x3ffU, 0U);
  pbl_writel(40U - 1U, SYSCON + 0x04U);
  const uint32_t clk_xtal = pbl_readl(RTC + 0x70U) & ~(3U << 27);
  const uint32_t lact_40 = esp32_timer_prep_apb_cfg(40U);
  pbl_writel(clk_xtal, RTC + 0x70U);
  pbl_writel(lact_40, ESP32_LACT_CONFIG_REG);
  ROM_UPDATE_CPU_FREQ(40U);
  ROM_DELAY_US(15U);

  // Power down 320 MHz BBPLL and internal analog I2C.
  prv_rmw(RTC + 0x00U, RTC_BBPLL_PU_BITS, RTC_BBPLL_PD_BITS);

  // Step 40 MHz XTAL -> 2 MHz (div 20) with back-to-back LACT update, then 1.00 V.
  const uint32_t sys_2m = (pbl_readl(SYSCON + 0x00U) & ~0x3ffU) | (20U - 1U);
  const uint32_t lact_2 = esp32_timer_prep_apb_cfg(2U);
  pbl_writel(sys_2m, SYSCON + 0x00U);
  pbl_writel(lact_2, ESP32_LACT_CONFIG_REG);
  pbl_writel(2U - 1U, SYSCON + 0x04U);
  ROM_UPDATE_CPU_FREQ(2U);
  pbl_writel(RTC_STORE_VAL((2U * 1000000U) >> 12), RTC + 0xb4U);
  prv_rmw(RTC + 0x7cU, 7U << 11, DIG_DBIAS_2M << 11);
}

PBL_SECTION_RAM void esp32_idle_wake_80mhz(void) {
  if (!s_in_xtal_2m) {
    return;
  }

  // Raise core voltage before stepping frequency up.
  prv_rmw(RTC + 0x7cU, 7U << 11, DIG_DBIAS_80M << 11);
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

void esp32_idle_bt_set_sleep_us(uint32_t sleep_us) {
  uint32_t margin = sleep_us / 500U;
  if (margin < BT_WAKE_MARGIN_US) {
    margin = BT_WAKE_MARGIN_US;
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

const struct pbl_idle_state pbl_soc_idle_states[] = {
  [SOC_ESP32_IDLE_WFI] = {.name = "wfi", .min_ticks = 1, .exit_ticks = 0, .enter = prv_enter_wfi},
  [SOC_ESP32_IDLE_XTAL_2M] = {
    .name = "xtal2m",
    .min_ticks = PBL_US_TO_TICKS_CEIL(3000U),
    .exit_ticks = PBL_US_TO_TICKS_CEIL(500U),
    .enter = prv_enter_xtal_2m,
  },
};
const size_t pbl_soc_num_idle_states = PBL_ARRAY_SIZE(pbl_soc_idle_states);

static int prv_init(const struct pbl_device *dev) {
  (void)dev;
  // Clear U0RXD internal pull-up so it does not leak into an unpowered CP2104.
  pbl_modifyl(IO_MUX_FUN_PU, 0U, IO_MUX_U0RXD);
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
#endif
