/* SPDX-FileCopyrightText: 2019-2026 Espressif Systems (Shanghai) CO LTD */
/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "psram.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/section.h>
#include <pbl/system/psram.h>
#include <pbl/util/bits.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>

#include <devicetree/regs.h>
#include <hardware/esp32c3_gpio.h>

// SPI0 serves the cache, SPI1 sends commands; both share the memory bus.
#define SPI0 0x60003000U
#define SPI1 0x60002000U

#define SPI_ADDR          0x04U
#define SPI_CTRL          0x08U
#define SPI_CTRL1         0x0cU
#define SPI_CTRL2         0x10U
#define SPI_CLOCK         0x14U
#define SPI_USER          0x18U
#define SPI_USER1         0x1cU
#define SPI_USER2         0x20U
#define SPI_MOSI_DLEN     0x24U
#define SPI_MISO_DLEN     0x28U
#define SPI_MISC          0x34U
#define SPI_CACHE_SCTRL   0x40U
#define SPI_SRAM_CMD      0x44U
#define SPI_SRAM_DRD_CMD  0x48U
#define SPI_SRAM_DWR_CMD  0x4cU
#define SPI_SRAM_CLK      0x50U
#define SPI_CALI          0xa8U
#define SPI_SMEM_CALI     0xbcU
#define SPI_SMEM_DIN_MODE 0xc0U
#define SPI_SMEM_DIN_NUM  0xc4U
#define SPI_SMEM_AC       0xdcU
#define SPI_DDR           0xe0U
#define SPI_SMEM_DDR      0xe4U
#define SPI_CORE_CLK_SEL  0xecU
#define SPI_DATE          0x3fcU

#ifdef CONFIG_SOC_ESP32S3_MEMORY_80M
#define BUS_MHZ 160U
#else
#define BUS_MHZ 80U
#endif
#define CLOCK_DIV(n) ((((n) - 1U) << 16) | (((n) / 2U - 1U) << 8) | ((n) - 1U))

#define SCTRL_USR_SCMD_4BYTE PBL_BIT(0)
#define SCTRL_USR_WR_DUMMY   PBL_BIT(3)
#define SCTRL_USR_RD_DUMMY   PBL_BIT(4)
#define SCTRL_USR_RCMD       PBL_BIT(5)
#define SCTRL_RDUMMY_LEN     PBL_GENMASK(11, 6)
#define SCTRL_ADDR_BITLEN    PBL_GENMASK(19, 14)
#define SCTRL_USR_WCMD       PBL_BIT(20)
#define SCTRL_SRAM_OCT       PBL_BIT(21)
#define SCTRL_WDUMMY_LEN     PBL_GENMASK(27, 22)

#define SRAM_CMD_OCT    PBL_GENMASK(22, 18)
#define SRAM_CMD_BITLEN PBL_GENMASK(31, 28)
#define SRAM_CMD_VALUE  PBL_GENMASK(15, 0)

#define SMEM_CALI_TUNING PBL_GENMASK(4, 1)
#define SMEM_CALI_ON     (PBL_BIT(1) | PBL_BIT(0))  // and its clock, on from reset
#define SMEM_CALI_DUMMY  PBL_GENMASK(4, 2)

#define SMEM_AC_CS_SETUP      PBL_BIT(0)
#define SMEM_AC_CS_HOLD       PBL_BIT(1)
#define SMEM_AC_CS_SETUP_TIME PBL_GENMASK(6, 2)
#define SMEM_AC_CS_HOLD_TIME  PBL_GENMASK(11, 7)
#define SMEM_AC_CS_HOLD_DELAY PBL_GENMASK(30, 25)

#define DDR_EN        PBL_BIT(0)
#define DDR_VAR_DUMMY PBL_BIT(1)
#define DDR_RDAT_SWP  PBL_BIT(2)
#define DDR_WDAT_SWP  PBL_BIT(3)

#define DATE_SMEM_CLK_DRV PBL_GENMASK(1, 0)
#define DATE_FMEM_CLK_DRV PBL_GENMASK(3, 2)
#define DATE_CLK_DRV_EN   PBL_BIT(4)

#define SYSCON_SRAM_ACE0_ATTR 0x60026058U
#define SRAM_ACE0_ECC         PBL_BIT(8)

#define CS1_PIN 26U

// The MMU table is shared by both buses: 64 KiB pages, 512 entries from 0x3c000000.
#define MMU_TABLE   0x600c5000U
#define MMU_ENTRIES 512U
#define MMU_PAGE    0x10000U
#define MMU_INVALID PBL_BIT(14)
#define MMU_SPIRAM  PBL_BIT(15)
#define DBUS_BASE   0x3c000000U
// Past the largest flash the bus can hold in its lower half.
#define FIRST_ENTRY 256U
#define MAP_BASE    (DBUS_BASE + FIRST_ENTRY * MMU_PAGE)

// AP Memory octal commands; the byte is sent on both clock edges.
#define CMD_READ      0x0000U
#define CMD_WRITE     0x8080U
#define CMD_REG_READ  0x4040U
#define CMD_REG_WRITE 0xc0c0U

#define RD_DUMMY_BITS     (2U * (10U - 1U))
#define WR_DUMMY_BITS     (2U * (5U - 1U))
#define REG_RD_DUMMY_BITS (2U * (5U - 1U))

#define VENDOR_AP    0x0dU
#define VENDOR_UNILC 0x1aU

#define ROM_OPI_DTR_MODE 7
typedef void (*rom_exec_cmd_t)(int spi, int mode, uint32_t cmd, int cmd_bits, uint32_t addr,
                               int addr_bits, int dummy_bits, uint8_t *mosi, int mosi_bits,
                               uint8_t *miso, int miso_bits, uint32_t cs_mask, bool write_erase);
#define ROM_OPIFLASH_EXEC_CMD     ((rom_exec_cmd_t)0x400008b8U)
#define ROM_OPIFLASH_PIN_CONFIG   ((void (*)(void))0x40000894U)
#define ROM_SPI_SET_DTR_SWAP_MODE ((void (*)(int spi, bool wr, bool rd))0x4000093cU)
#define ROM_CACHE_INVALIDATE_ADDR ((int (*)(uint32_t addr, uint32_t size))0x400016b0U)
#define ROM_CACHE_WRITEBACK_ADDR  ((int (*)(uint32_t addr, uint32_t size))0x400016c8U)

enum psram_state {
  PSRAM_UNTRIED,
  PSRAM_READY,
  PSRAM_NO_CLOCK,
  PSRAM_NO_ANSWER,
  PSRAM_UNKNOWN_SIZE,
  PSRAM_TEST_FAILED,
};

static struct {
  enum psram_state state;
  uint8_t mr[4];
  uint32_t size;
  uint32_t taken;
  uint32_t bad_addr;
  uint32_t mhz;
  uint32_t tuned;  // the tuning points that read back right, a bit each
} s_psram;

static const uint8_t s_spi1_saved[] = {
  SPI_ADDR,  SPI_CTRL,  SPI_CTRL1,     SPI_CTRL2,     SPI_CLOCK, SPI_USER,
  SPI_USER1, SPI_USER2, SPI_MOSI_DLEN, SPI_MISO_DLEN, SPI_MISC,  SPI_DDR,
};

static void prv_exec(uint32_t cmd, uint32_t addr, unsigned dummy_bits, uint8_t *mosi,
                     unsigned mosi_bits, uint8_t *miso, unsigned miso_bits) {
  ROM_OPIFLASH_EXEC_CMD(1, ROM_OPI_DTR_MODE, cmd, 16, addr, 32, (int)dummy_bits, mosi,
                        (int)mosi_bits, miso, (int)miso_bits, PBL_BIT(1), false);
}

static void prv_pins(void) {
  ROM_OPIFLASH_PIN_CONFIG();
  // Full drive on the bus, as ESP-IDF sets it for octal memory
  pbl_modifyl(DATE_SMEM_CLK_DRV | DATE_FMEM_CLK_DRV,
              DATE_CLK_DRV_EN | DATE_SMEM_CLK_DRV | DATE_FMEM_CLK_DRV, SPI0 + SPI_DATE);
  static const uint8_t pins[] = {27, 28, 31, 32, 33, 34, 35, 36, 37, CS1_PIN};
  for (size_t i = 0; i < PBL_ARRAY_SIZE(pins); i++) {
    pbl_modifyl(0U, IO_MUX_FUN_DRV_MASK, PBL_DT_REG_IO_MUX + ESP32C3_IO_MUX_GPIO_OFFSET(pins[i]));
  }
  // Function 0 of the pin is the second chip select
  pbl_modifyl(IO_MUX_MCU_SEL_MASK, 0U, PBL_DT_REG_IO_MUX + ESP32C3_IO_MUX_GPIO_OFFSET(CS1_PIN));

#ifdef CONFIG_SOC_ESP32S3_MEMORY_80M
  // The flash's hold and write-protect pins as data lines
  for (unsigned pin = 27U; pin <= 28U; pin++) {
    pbl_modifyl(IO_MUX_MCU_SEL_MASK, IO_MUX_FUN_IE,
                PBL_DT_REG_IO_MUX + ESP32C3_IO_MUX_GPIO_OFFSET(pin));
  }
#endif

  pbl_modifyl(SMEM_AC_CS_SETUP_TIME | SMEM_AC_CS_HOLD_TIME | SMEM_AC_CS_HOLD_DELAY,
              SMEM_AC_CS_SETUP | SMEM_AC_CS_HOLD | PBL_FIELD_PREP(SMEM_AC_CS_SETUP_TIME, 3U) |
                  PBL_FIELD_PREP(SMEM_AC_CS_HOLD_TIME, 3U) |
                  PBL_FIELD_PREP(SMEM_AC_CS_HOLD_DELAY, 2U),
              SPI0 + SPI_SMEM_AC);
  pbl_modifyl(SRAM_ACE0_ECC, 0U, SYSCON_SRAM_ACE0_ATTR);
}

// Set the chip's latency and drive over SPI1, then see that it stores a word.
static bool prv_probe(void) {
  uint8_t mr01[2] = {0};
  prv_exec(CMD_REG_READ, 0U, REG_RD_DUMMY_BITS, nullptr, 0U, mr01, 16U);
  // Fixed latency of 10 clocks, full drive
  mr01[0] = (uint8_t)((mr01[0] & 0xc0U) | PBL_BIT(5) | (2U << 2));
  prv_exec(CMD_REG_WRITE, 0U, 0U, mr01, 16U, nullptr, 0U);

  uint32_t sent = 0x5a6b7c8dU;
  uint32_t back = 0U;
  prv_exec(CMD_WRITE, 0U, WR_DUMMY_BITS, (uint8_t *)&sent, 32U, nullptr, 0U);
  prv_exec(CMD_READ, 0U, RD_DUMMY_BITS, nullptr, 0U, (uint8_t *)&back, 32U);
  if (back != sent) {
    return false;
  }
  sent = ~sent;
  prv_exec(CMD_WRITE, 0U, WR_DUMMY_BITS, (uint8_t *)&sent, 32U, nullptr, 0U);
  prv_exec(CMD_READ, 0U, RD_DUMMY_BITS, nullptr, 0U, (uint8_t *)&back, 32U);
  if (back != sent) {
    return false;
  }

  prv_exec(CMD_REG_READ, 0U, REG_RD_DUMMY_BITS, nullptr, 0U, &s_psram.mr[0], 16U);
  prv_exec(CMD_REG_READ, 2U, REG_RD_DUMMY_BITS, nullptr, 0U, &s_psram.mr[2], 16U);
  return true;
}

static uint32_t prv_density_bytes(uint8_t mr2) {
  switch (mr2 & 7U) {
    case 1:
      return 4U << 20;
    case 3:
      return 8U << 20;
    case 5:
      return 16U << 20;
    case 7:
      return 32U << 20;
    default:
      return 0U;
  }
}

// How the cache reads and writes the chip through SPI0
static void prv_cache_phases(void) {
  pbl_modifyl(SRAM_CMD_BITLEN | SRAM_CMD_VALUE,
              PBL_FIELD_PREP(SRAM_CMD_BITLEN, 15U) | PBL_FIELD_PREP(SRAM_CMD_VALUE, CMD_WRITE),
              SPI0 + SPI_SRAM_DWR_CMD);
  pbl_modifyl(SRAM_CMD_BITLEN | SRAM_CMD_VALUE,
              PBL_FIELD_PREP(SRAM_CMD_BITLEN, 15U) | PBL_FIELD_PREP(SRAM_CMD_VALUE, CMD_READ),
              SPI0 + SPI_SRAM_DRD_CMD);
  pbl_modifyl(SCTRL_ADDR_BITLEN | SCTRL_RDUMMY_LEN | SCTRL_WDUMMY_LEN,
              SCTRL_USR_WCMD | SCTRL_USR_RCMD | SCTRL_USR_SCMD_4BYTE | SCTRL_USR_RD_DUMMY |
                  SCTRL_USR_WR_DUMMY | PBL_FIELD_PREP(SCTRL_ADDR_BITLEN, 31U) |
                  PBL_FIELD_PREP(SCTRL_RDUMMY_LEN, RD_DUMMY_BITS - 1U) |
                  PBL_FIELD_PREP(SCTRL_WDUMMY_LEN, WR_DUMMY_BITS - 1U),
              SPI0 + SPI_CACHE_SCTRL);
  pbl_modifyl(DDR_WDAT_SWP | DDR_RDAT_SWP, DDR_VAR_DUMMY | DDR_EN, SPI0 + SPI_SMEM_DDR);
  pbl_modifyl(0U, SRAM_CMD_OCT, SPI0 + SPI_SRAM_CMD);
  pbl_modifyl(0U, SCTRL_SRAM_OCT, SPI0 + SPI_CACHE_SCTRL);
}

static void prv_map(uint32_t pages, bool mapped) {
  volatile uint32_t *table = (volatile uint32_t *)MMU_TABLE;
  for (uint32_t i = 0; i < pages; i++) {
    table[FIRST_ENTRY + i] = mapped ? (i | MMU_SPIRAM) : MMU_INVALID;
  }
}

static uint32_t prv_pattern(uint32_t offset) {
  return (offset * 2654435761U) ^ 0xa5c33c5aU;
}

// Words spread over the whole chip, read back from the chip rather than from the cache. A
// wrong size or a bad address line shows as one word in another's place. A salt of its own for each
// test, or writes that do nothing would pass on what the last one left.
static bool prv_test(uint32_t size, uint32_t salt) {
  const uint32_t step = 0x8000U;
  for (unsigned pass = 0; pass < 2U; pass++) {
    for (uint32_t offset = 0; offset < size; offset += step) {
      volatile uint32_t *word = (volatile uint32_t *)(MAP_BASE + offset + (offset >> 13 & 0x7ffcU));
      if (pass == 0U) {
        *word = prv_pattern(offset) ^ salt;
        ROM_CACHE_WRITEBACK_ADDR((uint32_t)word, 4U);
        ROM_CACHE_INVALIDATE_ADDR((uint32_t)word, 4U);
      } else if (*word != (prv_pattern(offset) ^ salt)) {
        s_psram.bad_addr = (uint32_t)word;
        return false;
      }
    }
  }
  return true;
}

#ifdef CONFIG_SOC_ESP32S3_MEMORY_80M
#define CTRL_FREAD_DIO    PBL_BIT(23)
#define CTRL_FREAD_QIO    PBL_BIT(24)
#define USER1_DUMMY       PBL_GENMASK(5, 0)
#define USER2_COMMAND     PBL_GENMASK(15, 0)
#define FLASH_QUAD_ENABLE PBL_BIT(9)
#define ROM_FLASH_CHIP    (*(void *const *)0x3fceffe4U)
#define CACHE_STATE              0x600c4130U
#define CACHE_STATE_IDLE         0x001001U
#define ROM_CACHE_SUSPEND_ICACHE ((uint32_t (*)(void))0x4000189cU)
#define ROM_CACHE_RESUME_ICACHE  ((void (*)(uint32_t autoload))0x400018a8U)
#define ROM_CACHE_SUSPEND_DCACHE ((uint32_t (*)(void))0x400018b4U)
#define ROM_CACHE_RESUME_DCACHE  ((void (*)(uint32_t autoload))0x400018c0U)
#define ROM_READ_STATUS2  ((int (*)(void *chip, uint32_t *status))0x40000abcU)

// Input delay for the PSRAM at 80 MHz from the 160 MHz bus clock: ESP-IDF's
// mspi_timing_tuning_configs.h. Mode of the input pins, clocks of delay, extra dummy clocks.
static const struct {
  uint8_t mode, num, dummy;
} s_points[] = {{0, 0, 0}, {4, 2, 2}, {2, 1, 2}, {4, 1, 2}, {1, 0, 1}, {4, 0, 2}, {0, 0, 1},
                {4, 2, 3}, {2, 1, 3}, {4, 1, 3}, {1, 0, 2}, {4, 0, 3}, {0, 0, 2}, {4, 2, 4}};
#define DEFAULT_POINT 5U

// Double the bus clock with the flash and PSRAM dividers raised first, so neither runs too fast.
// Nothing may be fetched from flash between the writes: runs from RAM with the caches suspended.
// pbl_modifyl() would not do, its interrupt lock is in flash.
PBL_SECTION_RAM static void prv_bus_160m(uint32_t core, uint32_t ctrl, uint32_t user1,
                                         uint32_t user2) {
  const uint32_t icache = ROM_CACHE_SUSPEND_ICACHE();
  const uint32_t dcache = ROM_CACHE_SUSPEND_DCACHE();
  // They can return before a line being read ahead has arrived
  while (pbl_readl(CACHE_STATE) != CACHE_STATE_IDLE) {
  }
  pbl_writel(CLOCK_DIV(4U), SPI0 + SPI_CLOCK);
  pbl_writel(CLOCK_DIV(4U), SPI1 + SPI_CLOCK);
  pbl_writel(CLOCK_DIV(4U), SPI0 + SPI_SRAM_CLK);
  pbl_writel(core, SPI0 + SPI_CORE_CLK_SEL);
  pbl_writel(ctrl, SPI0 + SPI_CTRL);
  pbl_writel(user1, SPI0 + SPI_USER1);
  pbl_writel(user2, SPI0 + SPI_USER2);
  pbl_writel(CLOCK_DIV(2U), SPI0 + SPI_CLOCK);
  ROM_CACHE_RESUME_DCACHE(dcache);
  ROM_CACHE_RESUME_ICACHE(icache);
  __asm volatile("isync" ::: "memory");
}

static void prv_set_delay(uint32_t cali, unsigned i) {
  // Eight data pins and the strobe
  pbl_writel(s_points[i].mode * 0x1249249U, SPI0 + SPI_SMEM_DIN_MODE);
  pbl_writel(s_points[i].num * 0x15555U, SPI0 + SPI_SMEM_DIN_NUM);
  pbl_modifyl(SMEM_CALI_TUNING,
              s_points[i].dummy == 0U
                  ? 0U
                  : SMEM_CALI_ON | PBL_FIELD_PREP(SMEM_CALI_DUMMY, s_points[i].dummy),
              cali);
}

// Read a pattern back with every delay and take the middle of the longest run that works.
// Returns the point, or -1 when none does.
static int prv_tune(void) {
  uint32_t sent[8], back[8];
  for (size_t i = 0; i < PBL_ARRAY_SIZE(sent); i++) {
    sent[i] = i % 2U == 0U ? 0xa5ff005aU : ~0xa5ff005aU;
  }
  prv_exec(CMD_WRITE, 0U, WR_DUMMY_BITS, (uint8_t *)sent, 8U * sizeof(sent), nullptr, 0U);
  pbl_writel(CLOCK_DIV(2U), SPI1 + SPI_CLOCK);
  unsigned run = 0U, best = 0U, end = 0U;
  for (unsigned i = 0; i < PBL_ARRAY_SIZE(s_points); i++) {
    prv_set_delay(SPI1 + SPI_CALI, i);
    bool good = true;
    for (unsigned n = 0; good && n < 16U; n++) {
      memset(back, 0, sizeof(back));
      prv_exec(CMD_READ, 0U, RD_DUMMY_BITS, nullptr, 0U, (uint8_t *)back, 8U * sizeof(back));
      good = memcmp(back, sent, sizeof(back)) == 0;
    }
    s_psram.tuned |= (uint32_t)good << i;
    run = good ? run + 1U : 0U;
    if (run > best) {
      best = run;
      end = i;
    }
  }
  pbl_modifyl(SMEM_CALI_TUNING, 0U, SPI1 + SPI_CALI);
  // ESP-IDF's choice: a run too short or too long to have a clear middle takes the default
  return best == 0U ? -1 : best <= 2U || best >= 6U ? (int)DEFAULT_POINT : (int)(end - (best - 1U) / 2U);
}
#endif

void esp32s3_psram_init(uint32_t cpu_hz) {
  // The bus clock is 80 MHz only with the CPU on the PLL and the ROM's divider
  if (cpu_hz < 80000000U || (pbl_readl(SPI0 + SPI_CORE_CLK_SEL) & 3U) != 0U) {
    s_psram.state = PSRAM_NO_CLOCK;
    return;
  }

#ifdef CONFIG_SOC_ESP32S3_MEMORY_80M
  uint32_t status = 0U;
  const bool quad = ROM_READ_STATUS2(ROM_FLASH_CHIP, &status) == 0 && (status & FLASH_QUAD_ENABLE);
#endif
  uint32_t saved[PBL_ARRAY_SIZE(s_spi1_saved)];
  for (size_t i = 0; i < PBL_ARRAY_SIZE(saved); i++) {
    saved[i] = pbl_readl(SPI1 + s_spi1_saved[i]);
  }

  prv_pins();
#ifdef CONFIG_SOC_ESP32S3_MEMORY_80M
  uint32_t ctrl = pbl_readl(SPI0 + SPI_CTRL), user1 = pbl_readl(SPI0 + SPI_USER1),
           user2 = pbl_readl(SPI0 + SPI_USER2);
  if (quad) {
    ctrl = (ctrl & ~CTRL_FREAD_DIO) | CTRL_FREAD_QIO;
    user1 = (user1 & ~USER1_DUMMY) | 5U;
    user2 = (user2 & ~USER2_COMMAND) | 0xebU;
  }
  pbl_irq_lock();
  prv_bus_160m((pbl_readl(SPI0 + SPI_CORE_CLK_SEL) & ~3U) | 2U, ctrl, user1, user2);
  pbl_irq_unlock();
#endif
  // 20 MHz for the commands
  pbl_writel(CLOCK_DIV(BUS_MHZ / 20U), SPI1 + SPI_CLOCK);
  pbl_modifyl(0U, DDR_VAR_DUMMY, SPI1 + SPI_DDR);
  ROM_SPI_SET_DTR_SWAP_MODE(1, false, false);
  const bool found = prv_probe();
#ifdef CONFIG_SOC_ESP32S3_MEMORY_80M
  const int point = found ? prv_tune() : -1;
#endif
  // Flash commands go through SPI1 too: leave it as the ROM had it
  for (size_t i = 0; i < PBL_ARRAY_SIZE(saved); i++) {
    pbl_writel(saved[i], SPI1 + s_spi1_saved[i]);
  }
#ifdef CONFIG_SOC_ESP32S3_MEMORY_80M
  pbl_writel(CLOCK_DIV(BUS_MHZ / 40U), SPI1 + SPI_CLOCK);
#endif
  if (!found) {
    s_psram.state = PSRAM_NO_ANSWER;
    return;
  }

  const uint32_t size =
      PBL_MIN(prv_density_bytes(s_psram.mr[2]), (MMU_ENTRIES - FIRST_ENTRY) * MMU_PAGE);
  if (size == 0U) {
    s_psram.state = PSRAM_UNKNOWN_SIZE;
    return;
  }

  // 40 MHz needs no timing calibration
  pbl_writel(CLOCK_DIV(BUS_MHZ / 40U), SPI0 + SPI_SRAM_CLK);
  pbl_modifyl(SMEM_CALI_TUNING, 0U, SPI0 + SPI_SMEM_CALI);
  pbl_writel(0U, SPI0 + SPI_SMEM_DIN_MODE);
  pbl_writel(0U, SPI0 + SPI_SMEM_DIN_NUM);
  s_psram.mhz = 40U;
  prv_cache_phases();
  prv_map(size / MMU_PAGE, true);

  bool good = prv_test(size, 0U);
#ifdef CONFIG_SOC_ESP32S3_MEMORY_80M
  if (good && point >= 0) {
    prv_set_delay(SPI0 + SPI_SMEM_CALI, (unsigned)point);
    pbl_writel(CLOCK_DIV(BUS_MHZ / 80U), SPI0 + SPI_SRAM_CLK);
    s_psram.mhz = 80U;
    if (!prv_test(size, UINT32_MAX)) {
      pbl_writel(CLOCK_DIV(BUS_MHZ / 40U), SPI0 + SPI_SRAM_CLK);
      prv_set_delay(SPI0 + SPI_SMEM_CALI, 0U);
      s_psram.mhz = 40U;
      good = prv_test(size, 0x55555555U);
    }
  }
#endif
  if (!good) {
    prv_map(size / MMU_PAGE, false);
    s_psram.state = PSRAM_TEST_FAILED;
    return;
  }
  s_psram.size = size;
  s_psram.state = PSRAM_READY;
}

size_t pbl_psram_size(void) {
  return s_psram.size;
}

size_t pbl_psram_free(void) {
  return s_psram.size - s_psram.taken;
}

void *pbl_psram_alloc(size_t size) {
  void *mem = nullptr;
  size = (size + 3U) & ~(size_t)3U;

  pbl_irq_lock();
  if (size != 0U && size <= s_psram.size - s_psram.taken) {
    mem = (void *)(MAP_BASE + s_psram.taken);
    s_psram.taken += size;
  }
  pbl_irq_unlock();

  if (mem != nullptr) {
    memset(mem, 0, size);
  }
  return mem;
}

#ifdef CONFIG_SHELL
#include <pbl/shell/shell.h>

static int prv_cmd_psram(const struct pbl_shell *sh, size_t argc, char **argv) {
  static const char *const states[] = {
    [PSRAM_UNTRIED] = "not tried",
    [PSRAM_READY] = "ready",
    [PSRAM_NO_CLOCK] = "skipped: the memory bus is not at 80 MHz",
    [PSRAM_NO_ANSWER] = "no chip answered",
    [PSRAM_UNKNOWN_SIZE] = "chip of unknown size",
    [PSRAM_TEST_FAILED] = "failed its memory test",
  };
  pbl_shell_print(sh, "PSRAM %s", states[s_psram.state]);
  if (s_psram.state == PSRAM_READY) {
    pbl_shell_print(sh, "%u KiB at 0x%08x, %u KiB taken, %u MHz (tuning points %04x), flash %s",
                    (unsigned)(s_psram.size >> 10), (unsigned)MAP_BASE,
                    (unsigned)(s_psram.taken >> 10), (unsigned)s_psram.mhz,
                    (unsigned)s_psram.tuned,
                    pbl_readl(SPI0 + SPI_CTRL) & PBL_BIT(24) ? "QIO" : "DIO");
  }
  if (s_psram.state == PSRAM_TEST_FAILED) {
    pbl_shell_print(sh, "first bad word at 0x%08x", (unsigned)s_psram.bad_addr);
  }
  if (s_psram.state != PSRAM_UNTRIED && s_psram.state != PSRAM_NO_CLOCK) {
    pbl_shell_print(sh, "mode registers %02x %02x %02x %02x: vendor 0x%02x%s", s_psram.mr[0],
                    s_psram.mr[1], s_psram.mr[2], s_psram.mr[3], s_psram.mr[1] & 0x1fU,
                    (s_psram.mr[1] & 0x1fU) == VENDOR_AP      ? " (AP Memory)"
                    : (s_psram.mr[1] & 0x1fU) == VENDOR_UNILC ? " (UnilC)"
                                                              : "");
  }
  return 0;
}

PBL_SHELL_CMD_REGISTER(psram, nullptr, "External RAM status", prv_cmd_psram);
#endif
