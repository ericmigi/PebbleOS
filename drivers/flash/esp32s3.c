/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/flash/esp32s3.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/section.h>
#include <pbl/util/math.h>
#include <pbl/util/units.h>

#include <devicetree/partitions.h>
#ifdef CONFIG_SOC_ESP32S3_CORE1
#include <pbl/soc/esp32s3/core1.h>
#endif

#ifdef CONFIG_X4_READER_OTA
#include "x4_ota_priv.h"

#include <pbl/x4_ota.h>
#endif

// SPI1 flash and cache routines from the Espressif ROM linker maps.
typedef int (*rom_fn_t)(uint32_t a0, uint32_t a1, uint32_t a2);
typedef int (*rom_config_param_t)(uint32_t device_id, uint32_t chip_size, uint32_t block_size,
                                  uint32_t sector_size, uint32_t page_size, uint32_t status_mask);
#ifdef CONFIG_SOC_ESP32
#define ROM_SPIFLASH_READ         ((rom_fn_t)0x40062ed8U)
#define ROM_CACHE_DISABLE ((void (*)(unsigned))0x40009ab8U)
#define ROM_CACHE_ENABLE ((void (*)(unsigned))0x40009a84U)
#define SPI1_USER  0x3ff4201cU
#define SPI1_USER1 0x3ff42020U
#define SPI0_USER  0x3ff4301cU
#define SPI0_USER1 0x3ff43020U
#define PRO_CACHE_CTRL1 0x3ff00044U
#define SPI1_CMD 0x3ff42000U
#define SPI1_ADDR 0x3ff42004U
#define SPI1_STATUS 0x3ff42010U
#define SPI1_W0 0x3ff42080U
#define SPI_CMD_RDSR (1U << 27)
#define SPI_CMD_PP (1U << 25)
#define SPI_CMD_SE (1U << 24)
#define SPI_STATUS_WIP 1U
#define ROM_ENABLE_WRITE ((int (*)(void *))0x40062320U)
#define ROM_FLASH_CHIP ((void *)0x3ffae270U)
#define SPI_USER_DUMMY (1U << 29)
#define SPI_USER1_ADDR_BITS (0x3fU << 26)
#define SPI_USER1_24_BITS (23U << 26)
#define SPI_CLASSIC_COMMAND_TIMEOUT_CYCLES 40000U
#define SPI_CLASSIC_WRITE_TIMEOUT_CYCLES 20000000U

static PBL_ALWAYS_INLINE uint32_t prv_classic_cycle(void) {
  uint32_t count;
  __asm volatile("rsr.ccount %0" : "=a"(count));
  return count;
}

static PBL_ALWAYS_INLINE bool prv_classic_cmd(uint32_t cmd) {
  const uint32_t start = prv_classic_cycle();
  pbl_writel(cmd, SPI1_CMD);
  while (pbl_readl(SPI1_CMD) != 0U) {
    if (prv_classic_cycle() - start >= SPI_CLASSIC_COMMAND_TIMEOUT_CYCLES) {
      return false;
    }
  }
  return true;
}

static PBL_ALWAYS_INLINE bool prv_classic_wait(void) {
  const uint32_t start = prv_classic_cycle();
  do {
    if (!prv_classic_cmd(SPI_CMD_RDSR)) {
      return false;
    }
    if ((pbl_readl(SPI1_STATUS) & SPI_STATUS_WIP) == 0U) {
      return true;
    }
  } while (prv_classic_cycle() - start < SPI_CLASSIC_WRITE_TIMEOUT_CYCLES);
  return false;
}

// Use the ROM write-enable sequence for the detected chip and manage the SPI1 FIFO here.
PBL_SECTION_RAM static int prv_classic_program(uint32_t addr, uint32_t buf, uint32_t len) {
  const uint32_t *src = (const uint32_t *)(uintptr_t)buf;
  pbl_writel(pbl_readl(SPI1_USER) & ~SPI_USER_DUMMY, SPI1_USER);
  pbl_writel((pbl_readl(SPI1_USER1) & ~SPI_USER1_ADDR_BITS) | SPI_USER1_24_BITS, SPI1_USER1);
  while (len != 0U) {
    const uint32_t chunk = len < 32U ? len : 32U;
    if (ROM_ENABLE_WRITE(ROM_FLASH_CHIP) != 0) {
      return -1;
    }
    pbl_writel(addr | (chunk << 24), SPI1_ADDR);
    for (uint32_t i = 0; i < chunk; i += sizeof(*src)) {
      pbl_writel(*src++, SPI1_W0 + i);
    }
    if (!prv_classic_cmd(SPI_CMD_PP) || !prv_classic_wait()) {
      return -1;
    }
    addr += chunk;
    len -= chunk;
  }
  return 0;
}

PBL_SECTION_RAM static int prv_classic_erase(uint32_t sector, uint32_t unused1, uint32_t unused2) {
  pbl_writel(pbl_readl(SPI1_USER) & ~SPI_USER_DUMMY, SPI1_USER);
  pbl_writel((pbl_readl(SPI1_USER1) & ~SPI_USER1_ADDR_BITS) | SPI_USER1_24_BITS, SPI1_USER1);
  if (ROM_ENABLE_WRITE(ROM_FLASH_CHIP) != 0) {
    return -1;
  }
  pbl_writel(sector << 12, SPI1_ADDR);
  return prv_classic_cmd(SPI_CMD_SE) && prv_classic_wait() ? 0 : -1;
}

#define ROM_SPIFLASH_WRITE prv_classic_program
#define ROM_SPIFLASH_ERASE_SECTOR prv_classic_erase

#else
#define ROM_SPIFLASH_ERASE_SECTOR ((rom_fn_t)0x400009fcU)
#define ROM_SPIFLASH_WRITE        ((rom_fn_t)0x40000a14U)
#define ROM_SPIFLASH_READ         ((rom_fn_t)0x40000a20U)
#define ROM_SPIFLASH_UNLOCK       ((rom_fn_t)0x40000a2cU)

#define ROM_SPIFLASH_CONFIG_PARAM ((rom_config_param_t)0x40000a50U)

#define ROM_CACHE_INVALIDATE_ADDR ((int (*)(uint32_t addr, uint32_t size))0x400016b0U)
#define ROM_CACHE_SUSPEND_ICACHE  ((uint32_t (*)(void))0x4000189cU)
#define ROM_CACHE_RESUME_ICACHE   ((void (*)(uint32_t autoload))0x400018a8U)
#define ROM_CACHE_SUSPEND_DCACHE  ((uint32_t (*)(void))0x400018b4U)
#define ROM_CACHE_RESUME_DCACHE   ((void (*)(uint32_t autoload))0x400018c0U)

struct rom_spiflash_chip {
  uint32_t device_id;
  uint32_t chip_size;
  uint32_t block_size;
  uint32_t sector_size;
  uint32_t page_size;
  uint32_t status_mask;
};
#define ROM_SPIFLASH_LEGACY_DATA (*(struct rom_spiflash_chip *const *)0x3fceffe4U)
#endif

#ifdef PART_CODE_OFFSET
#define CODE_END (PART_CODE_OFFSET + PART_CODE_SIZE)
#else
#define CODE_END 0U
#endif

#define CHUNK_SIZE 256U

#define EXTMEM_CACHE_STATE 0x600c4130U
#define ICACHE_STATE_MASK  0x000fffU
#define DCACHE_STATE_MASK  0xfff000U
#define ICACHE_STATE_IDLE  0x000001U
#define DCACHE_STATE_IDLE  0x001000U

// Shared I/D MMU table (64 KiB pages); bit 14 marks an entry invalid on ESP32-S3.
#define MMU_TABLE   0x600c5000U
#define MMU_INVALID (1U << 14)
#define MMU_PAGE    0x10000U

#ifdef CONFIG_X4_READER_OTA
static_assert(X4_OTA_A + X4_OTA_SIZE <= X4_OTA_TAIL);
static_assert(X4_OTA_TAIL + (X4_OTA_SIZE - X4_OTA_SPLIT) == CODE_END);
static_assert(X4_OTA_B == PART_SCRATCH_OFFSET && X4_OTA_SPLIT == PART_SCRATCH_SIZE);

static uint32_t prv_slot_page(void) {
  return pbl_readl(MMU_TABLE + (X4_OTA_A / MMU_PAGE) * sizeof(uint32_t));
}

bool pbl_flash_x4_ota_remapped(uint32_t addr, size_t len) {
  return addr < X4_OTA_A + X4_OTA_SIZE && addr + len > X4_OTA_A &&
         prv_slot_page() != X4_OTA_A / MMU_PAGE;
}

// Only allow an entire request inside the inactive slot. An unexpected mapping
// locks both slots. The bootloader, NVS and reserved code pages stay protected.
bool pbl_flash_x4_ota_protected(uint32_t addr, size_t len) {
  // Neither the updater nor the filesystem owns CrossPoint or the provisioning key.
  if ((addr < PART_CROSSPOINT_OFFSET + PART_CROSSPOINT_SIZE &&
       addr + len > PART_CROSSPOINT_OFFSET) ||
      (addr < X4_OTA_KEY + X4_OTA_SECTOR && addr + len > X4_OTA_KEY)) {
    return true;
  }
  if (addr < CODE_END) {
    if (addr >= X4_OTA_TAIL && len <= CODE_END - addr) {
      return prv_slot_page() != X4_OTA_A / MMU_PAGE;
    }
    return addr < X4_OTA_A || addr >= X4_OTA_A + X4_OTA_SIZE ||
           len > X4_OTA_A + X4_OTA_SIZE - addr || prv_slot_page() != X4_OTA_B / MMU_PAGE;
  }
  if (addr < X4_OTA_B + X4_OTA_SPLIT && addr + len > X4_OTA_B) {
    return addr < X4_OTA_B || len > X4_OTA_B + X4_OTA_SPLIT - addr ||
           prv_slot_page() != X4_OTA_A / MMU_PAGE;
  }
  return false;
}
#endif

static bool prv_code_protected(uint32_t addr, size_t len) {
#ifdef CONFIG_X4_READER_OTA
  return pbl_flash_x4_ota_protected(addr, len);
#else
  return addr < CODE_END;
#endif
}

// Extend the boot mapping through PFS on the readers. The upper 256 MMU entries
// belong to PSRAM. Keep write and erase invalidation in sync with the read window.
#if (defined(CONFIG_BOARD_XTEINK_X4_PRO) || defined(CONFIG_BOARD_BOOX_PICCO) || defined(CONFIG_BOARD_LILYGO_T5_S3_PRO)) && \
    defined(PART_FILESYSTEM_OFFSET)
#define FLASH_MAP_SIZE (PART_FILESYSTEM_OFFSET + PART_FILESYSTEM_SIZE)
static_assert(FLASH_MAP_SIZE >= CONFIG_FLASH_SIZE && FLASH_MAP_SIZE <= 256U * MMU_PAGE);
static_assert(FLASH_MAP_SIZE % MMU_PAGE == 0);
#else
#define FLASH_MAP_SIZE CONFIG_FLASH_SIZE
#endif

PBL_SECTION_RAM static int prv_rom_call(rom_fn_t fn, uint32_t a0, uint32_t a1, uint32_t a2,
                                        uint32_t addr, uint32_t len) {
#ifdef CONFIG_SOC_ESP32
  // The ROM SPI routines may change settings shared with the XIP controller.
  const uint32_t cache_ctrl1 = pbl_readl(PRO_CACHE_CTRL1);
  const uint32_t spi0_user = pbl_readl(SPI0_USER);
  const uint32_t spi0_user1 = pbl_readl(SPI0_USER1);
  const uint32_t spi1_user = pbl_readl(SPI1_USER);
  const uint32_t spi1_user1 = pbl_readl(SPI1_USER1);
  ROM_CACHE_DISABLE(0);
  int ret = fn(a0, a1, a2);
  pbl_writel(spi0_user, SPI0_USER);
  pbl_writel(spi0_user1, SPI0_USER1);
  pbl_writel(spi1_user, SPI1_USER);
  pbl_writel(spi1_user1, SPI1_USER1);
  pbl_writel(cache_ctrl1, PRO_CACHE_CTRL1);
  ROM_CACHE_ENABLE(0);
  __asm volatile("memw\n\tisync" ::: "memory");
#else
  uint32_t icache = ROM_CACHE_SUSPEND_ICACHE();
  // The S3 ROM suspend routines can return before the cache is idle.
  while ((pbl_readl(EXTMEM_CACHE_STATE) & ICACHE_STATE_MASK) != ICACHE_STATE_IDLE) {
  }
  uint32_t dcache = ROM_CACHE_SUSPEND_DCACHE();
  while ((pbl_readl(EXTMEM_CACHE_STATE) & DCACHE_STATE_MASK) != DCACHE_STATE_IDLE) {
  }
  int ret = fn(a0, a1, a2);

  for (uint32_t page = addr / MMU_PAGE;
       len != 0U && page <= (addr + len - 1U) / MMU_PAGE && page < FLASH_MAP_SIZE / MMU_PAGE;
       page++) {
    volatile uint32_t *entry = (volatile uint32_t *)MMU_TABLE + page;
    uint32_t value = *entry;

    *entry = MMU_INVALID;
    *entry = value;
  }

  ROM_CACHE_RESUME_DCACHE(dcache);
  ROM_CACHE_RESUME_ICACHE(icache);
#endif

  return ret;
}

static int prv_op(rom_fn_t fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t addr, uint32_t len) {
  int ret;

#ifdef CONFIG_X4_READER_OTA
  // Inactive A is not mapped. Invalidating this virtual range would touch the
  // live B mapping instead. The flash operation itself uses a0, a1 and a2.
  if (len && pbl_flash_x4_ota_remapped(addr, len)) {
    len = 0;
  }
#endif
  pbl_irq_lock();
#ifdef CONFIG_SOC_ESP32S3_CORE1
  esp32s3_core1_pause();
#endif
  ret = prv_rom_call(fn, a0, a1, a2, addr, len);

#ifndef CONFIG_SOC_ESP32
  if (len != 0U && addr < FLASH_MAP_SIZE) {
    ROM_CACHE_INVALIDATE_ADDR(CONFIG_FLASH_BASE + addr, PBL_MIN(len, FLASH_MAP_SIZE - addr));
  }
#endif
#ifdef CONFIG_SOC_ESP32S3_CORE1
  esp32s3_core1_resume();
#endif
  pbl_irq_unlock();

  return (ret == 0) ? 0 : -EIO;
}

static int prv_init(const struct pbl_flash *flash) {
#ifndef CONFIG_SOC_ESP32
  const struct rom_spiflash_chip *chip = ROM_SPIFLASH_LEGACY_DATA;
  int ret;

  ret = ROM_SPIFLASH_CONFIG_PARAM(chip->device_id, flash->geometry->size,
                                  flash->geometry->sector_size, flash->geometry->subsector_size,
                                  flash->geometry->page_size, chip->status_mask);
  if (ret != 0) {
    return -EIO;
  }

  ret = prv_op(ROM_SPIFLASH_UNLOCK, 0U, 0U, 0U, 0U, 0U);
  if (ret != 0) {
    return ret;
  }

#if FLASH_MAP_SIZE > CONFIG_FLASH_SIZE
  if (flash->geometry->size < FLASH_MAP_SIZE) {
    return -EINVAL;
  }
  // Populate unused entries only. Existing boot stubs map just code and resources.
  for (uint32_t page = CONFIG_FLASH_SIZE / MMU_PAGE; page < FLASH_MAP_SIZE / MMU_PAGE; page++) {
    pbl_writel(page, MMU_TABLE + page * sizeof(uint32_t));
  }
  __asm volatile("memw" ::: "memory");
#endif
  pbl_flash_set_map(flash, (const void *)CONFIG_FLASH_BASE, FLASH_MAP_SIZE);
#endif

  return 0;
}

static int prv_read(const struct pbl_flash *flash, uint32_t addr, void *buf, size_t len) {
  static uint32_t s_buf[CHUNK_SIZE / 4U];
  uint8_t *dst = buf;

  while (len > 0U) {
    uint32_t start = addr & ~3U;
    uint32_t skip = addr - start;
    size_t chunk = PBL_MIN(len, CHUNK_SIZE - skip);
    uint32_t span = (skip + chunk + 3U) & ~3U;
    int ret = prv_op(ROM_SPIFLASH_READ, start, (uint32_t)(uintptr_t)s_buf, span, 0U, 0U);

    if (ret != 0) {
      return ret;
    }

    memcpy(dst, (const uint8_t *)s_buf + skip, chunk);
    addr += chunk;
    dst += chunk;
    len -= chunk;
  }

  return 0;
}

static int prv_write(const struct pbl_flash *flash, uint32_t addr, const void *buf, size_t len) {
  static uint32_t s_buf[CHUNK_SIZE / 4U];
  const uint8_t *src = buf;

  if (prv_code_protected(addr, len)) {
    return -EACCES;
  }

  while (len > 0U) {
    uint32_t start = addr & ~3U;
    uint32_t skip = addr - start;
    // Keep each ROM program operation within one physical page.
    const size_t page_size = flash->geometry->page_size;
    const size_t page_remaining = page_size - addr % page_size;
    const size_t chunk = PBL_MIN(len, PBL_MIN(CHUNK_SIZE - skip, page_remaining));
    uint32_t span = (skip + chunk + 3U) & ~3U;
    int ret;

    memset(s_buf, 0xff, span);
    memcpy((uint8_t *)s_buf + skip, src, chunk);
    ret = prv_op(ROM_SPIFLASH_WRITE, start, (uint32_t)(uintptr_t)s_buf, span, start, span);
    if (ret != 0) {
      return ret;
    }

    addr += chunk;
    src += chunk;
    len -= chunk;
  }

  return 0;
}

static int prv_erase(const struct pbl_flash *flash, uint32_t addr, uint32_t size) {
  const uint32_t subsector = flash->geometry->subsector_size;

  if (size != flash->geometry->sector_size && size != subsector) {
    return -EINVAL;
  }

  if (prv_code_protected(addr, size)) {
    return -EACCES;
  }

  for (uint32_t offset = 0U; offset < size; offset += subsector) {
    int ret = prv_op(ROM_SPIFLASH_ERASE_SECTOR, (addr + offset) / subsector, 0U, 0U, addr + offset,
                     subsector);

    if (ret != 0) {
      return ret;
    }
  }

  return 0;
}

const struct pbl_flash_ops pbl_flash_esp32s3_ops = {
  .init = prv_init,
  .read = prv_read,
  .write = prv_write,
  .erase = prv_erase,
};

#include PBL_DT_INSTANCES(esp_esp32s3_flash)
