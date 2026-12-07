/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "esp32_idle.h"
#include "esp32_timer.h"

#include <string.h>

#include <pbl/kernel/init.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/reboot.h>
#include <pbl/kernel/section.h>
#include <pbl/kernel/time.h>
#include <pbl/util/bits.h>

#include <devicetree/regs.h>

#define DPORT   0x3ff00000U
#define RTC     0x3ff48000U
#define I2S0    0x3ff4f000U
#define TIMG0   0x3ff5f000U
#define TIMG1   0x3ff60000U
#define SYSCON  0x3ff66000U
#define I2S1    0x3ff6d000U
#define WDT_KEY 0x50d83aa1U

// Unused peripheral clocks gated at boot (keep TIMERS, SPI01, UART0, TIMG0, EFUSE, UART_MEM).
#define DPORT_UNUSED_PERIP_MASK                                                               \
  (PBL_BIT(3) | PBL_BIT(4) | PBL_BIT(5) | PBL_BIT(6) | PBL_BIT(7) | PBL_BIT(8) | PBL_BIT(9) | \
   PBL_BIT(10) | PBL_BIT(11) | PBL_BIT(12) | PBL_BIT(15) | PBL_BIT(16) | PBL_BIT(17) |        \
   PBL_BIT(18) | PBL_BIT(19) | PBL_BIT(20) | PBL_BIT(21) | PBL_BIT(22) | PBL_BIT(23) |        \
   PBL_BIT(25) | PBL_BIT(26))
#define DPORT_HWCRYPTO_MASK (PBL_BIT(0) | PBL_BIT(1) | PBL_BIT(2) | PBL_BIT(3))
// Unused WiFi/BT/SDIO/EMAC clocks; BT bits are re-enabled on demand by phy.c.
#define DPORT_WIFI_BT_SDIO_MASK \
  (0x00000406U | (0x61U << 11) | PBL_BIT(4) | PBL_BIT(5) | PBL_BIT(12) | PBL_BIT(13) | PBL_BIT(14))
#define DPORT_WIFI_CLK_RNG_EN PBL_BIT(15)
#define DPORT_I2S_CLK_MASK    (PBL_BIT(4) | PBL_BIT(21))
#define I2S_CLKM_CONF_OFF     0xacU
#define I2S_CLKA_ENA          PBL_BIT(21)

#define XTAL_HZ 40000000U
#define CPU_HZ  PBL_DT_PROP_CPU0_CLOCK_FREQUENCY
#define APB_HZ  PBL_DT_PROP_CLK_APB_CLOCK_FREQUENCY

#define RTC_STORE_VAL(v) (((v) & 0xffffU) | (((v) & 0xffffU) << 16))

// ROM entry points (esp32.rom.ld)
#define ROM_I2C_WRITE_REG       ((void (*)(uint8_t, uint8_t, uint8_t, uint8_t))0x400041a4U)
#define ROM_DELAY_US            ((void (*)(uint32_t))0x40008534U)
#define ROM_UPDATE_CPU_FREQ     ((void (*)(uint32_t))0x40008550U)
#define ROM_SPIFLASH_CONFIG_CLK ((int (*)(uint8_t, uint8_t))0x40062bc8U)

// Internal I2C BBPLL registers (regi2c_bbpll.h, clk_tree_ll.h) for 320 MHz PLL from 40 MHz XTAL.
#define I2C_BBPLL         0x66U
#define I2C_BBPLL_HOSTID  4U
#define RTC_BBPLL_PD_BITS (PBL_BIT(6) | PBL_BIT(8) | PBL_BIT(10) | PBL_BIT(18))

static void prv_disable_timer_watchdog(uintptr_t base) {
  pbl_writel(WDT_KEY, base + 0x64);
  pbl_writel(0, base + 0x48);
  pbl_writel(0, base + 0x64);
}

#if CPU_HZ == 80000000U || CPU_HZ == 160000000U
// Runs strictly in IRAM with interrupts masked (early boot or idle wake).
PBL_SECTION_RAM void esp32_clock_enable_pll(bool update_timer) {
  if (!update_timer) {
    // Ensure we start from 40 MHz XTAL before reconfiguring BBPLL at boot.
    pbl_writel(pbl_readl(RTC + 0x70) & ~(3U << 27), RTC + 0x70);
    ROM_UPDATE_CPU_FREQ(XTAL_HZ / 1000000U);
  }

  // Power up internal I2C and BBPLL, then program 320 MHz from 40 MHz XTAL.
  pbl_writel(pbl_readl(RTC + 0x00) & ~RTC_BBPLL_PD_BITS, RTC + 0x00);
  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 0U, 0x18U);
  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 1U, 0x20U);
  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 4U, 0x9aU);
  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 10U, 0x00U);
  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 12U, 0x00U);
  ROM_DELAY_US(15U);

  // DIG_DBIAS_80M_160M = 1.10 V (4).
  pbl_writel((pbl_readl(RTC + 0x7c) & ~(7U << 11)) | (4U << 11), RTC + 0x7c);

  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 11U, 0x43U);
  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 9U, 0x84U);
  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 2U, 0x00U);
  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 3U, 32U);
  ROM_I2C_WRITE_REG(I2C_BBPLL, I2C_BBPLL_HOSTID, 5U, (3U << 6) | 6U);
  ROM_DELAY_US(160U);

  if (!update_timer) {
    // Set SPI0/SPI1 flash divider to 2 (40 MHz once APB rises to 80 MHz).
    ROM_SPIFLASH_CONFIG_CLK(2U, 0U);
    ROM_SPIFLASH_CONFIG_CLK(2U, 1U);
  }

  // Select 80 MHz (0) or 160 MHz (1) from 320 MHz PLL; APB is fixed at 80 MHz.
  pbl_writel(CPU_HZ == 160000000U ? 1U : 0U, DPORT + 0x3c);
  pbl_writel(80U - 1U, SYSCON + 0x08);
  const uint32_t clk_conf = (pbl_readl(RTC + 0x70) & ~(3U << 27)) | (1U << 27);
  if (update_timer) {
    const uint32_t lact_cfg = esp32_timer_prep_apb_cfg(80U);
    pbl_writel(lact_cfg, ESP32_LACT_CONFIG_REG);
    pbl_writel(clk_conf, RTC + 0x70);
  } else {
    pbl_writel(clk_conf, RTC + 0x70);
  }
  ROM_UPDATE_CPU_FREQ(CPU_HZ / 1000000U);
  pbl_writel(RTC_STORE_VAL(APB_HZ >> 12), RTC + 0xb4);
  ROM_DELAY_US(30U);
}
#endif

void pbl_soc_early_init(void) {
#ifdef CONFIG_ESP32_BT_RESERVE_MEMORY
  extern uint8_t __esp32_ble_exchange_bss_start[], __esp32_ble_exchange_bss_end[];
  extern uint8_t __esp32_ble_dram_bss_start[], __esp32_ble_dram_bss_end[];
  memset(__esp32_ble_exchange_bss_start, 0,
         __esp32_ble_exchange_bss_end - __esp32_ble_exchange_bss_start);
  memset(__esp32_ble_dram_bss_start, 0, __esp32_ble_dram_bss_end - __esp32_ble_dram_bss_start);
#endif
#ifdef CONFIG_SAMSA
  extern uint8_t __samsa_arena_start[], __samsa_arena_end[];
  extern uint8_t __samsa_scratch_start[], __samsa_scratch_end[];
  memset(__samsa_arena_start, 0, __samsa_arena_end - __samsa_arena_start);
  memset(__samsa_scratch_start, 0, __samsa_scratch_end - __samsa_scratch_start);
#endif

  prv_disable_timer_watchdog(TIMG0);
  prv_disable_timer_watchdog(TIMG1);
  pbl_writel(WDT_KEY, RTC + 0xa4);
  pbl_writel(0, RTC + 0x8c);
  pbl_writel(0, RTC + 0xa4);

#if CPU_HZ == 80000000U || CPU_HZ == 160000000U
  esp32_clock_enable_pll(false);
#else
  // Select the crystal clock without changing its divider.
  pbl_modifyl(3U << 27, 0, RTC + 0x70);
  ROM_UPDATE_CPU_FREQ(CPU_HZ / 1000000U);
#endif
  pbl_cycles_per_sec_set(CPU_HZ);
  pbl_writel(RTC_STORE_VAL(XTAL_HZ / 1000000U), RTC + 0xb0);
  pbl_writel(RTC_STORE_VAL(APB_HZ >> 12), RTC + 0xb4);

  // Enable timer group zero and release reset.
  pbl_modifyl(0, 1U << 13, DPORT + 0xc0);
  pbl_modifyl(1U << 13, 0, DPORT + 0xc4);

  // Un-gate I2S0/1 briefly to switch them off the 160 MHz PLL, then gate their clocks
  // without re-asserting their resets (resetting I2S clears I2S_CLKA_ENA back to PLL_D2).
  pbl_modifyl(0, DPORT_I2S_CLK_MASK, DPORT + 0xc0);
  pbl_modifyl(DPORT_I2S_CLK_MASK, 0, DPORT + 0xc4);
  pbl_modifyl(0, I2S_CLKA_ENA, I2S0 + I2S_CLKM_CONF_OFF);
  pbl_modifyl(0, I2S_CLKA_ENA, I2S1 + I2S_CLKM_CONF_OFF);
  pbl_modifyl(DPORT_UNUSED_PERIP_MASK, 0, DPORT + 0xc0);
  pbl_modifyl(0, DPORT_UNUSED_PERIP_MASK & ~DPORT_I2S_CLK_MASK, DPORT + 0xc4);
  pbl_modifyl(DPORT_HWCRYPTO_MASK, 0, DPORT + 0x1c);
  pbl_modifyl(0, DPORT_HWCRYPTO_MASK, DPORT + 0x20);
  pbl_modifyl(DPORT_WIFI_BT_SDIO_MASK, DPORT_WIFI_CLK_RNG_EN, DPORT + 0xcc);
}

void pbl_soc_reset(void) {
  pbl_modifyl(0, 1U << 31, RTC);
  for (;;) {
  }
}
