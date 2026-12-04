/*
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 * SPDX-License-Identifier: Apache-2.0
 *
 * Memory regions, derived from the Kconfig memory layout symbols, which
 * default to the devicetree's memory and reserved memory nodes, or are set by
 * the SoC or board.
 *
 * SRAM is carved up sequentially from CONFIG_SRAM_BASE: the kernel gets
 * whatever is left after the worker and the app take their share at the end.
 * The app segment is sized for the largest app execution environment (2x, 3x
 * or 4x) the application supports, and is empty when it runs no apps.
 *
 * The worker and app segments are not memory regions: the firmware overwrites
 * them wholesale at runtime, so nothing may ever be linked into them. Only
 * their bounds are exported, as symbols.
 */

#define PBL_MAX(a, b) ((a) > (b) ? (a) : (b))

#define PBL_APP_RAM_2X_SIZE \
    (CONFIG_APP_RAM_2X_SEGMENT_SIZE + CONFIG_APP_RAM_2X_RUNTIME_SIZE)
#define PBL_APP_RAM_3X_SIZE \
    (CONFIG_APP_RAM_3X_SEGMENT_SIZE + CONFIG_APP_RAM_3X_RUNTIME_SIZE)
#define PBL_APP_RAM_4X_SIZE \
    (CONFIG_APP_RAM_4X_SEGMENT_SIZE + CONFIG_APP_RAM_4X_RUNTIME_SIZE)

#define PBL_APP_RAM_SIZE \
    PBL_MAX(PBL_APP_RAM_2X_SIZE, PBL_MAX(PBL_APP_RAM_3X_SIZE, PBL_APP_RAM_4X_SIZE))

/* Samsa runs the firmware calls of a worker on a stack of its own in the
 * worker's runtime RAM, which has no room to spare. */
#ifdef CONFIG_SAMSA_HOST_STACK_SIZE
#define PBL_WORKER_HOST_STACK_SIZE CONFIG_SAMSA_HOST_STACK_SIZE
#else
#define PBL_WORKER_HOST_STACK_SIZE 0
#endif

#define PBL_WORKER_RAM_SIZE \
    (CONFIG_WORKER_RAM_SEGMENT_SIZE + CONFIG_WORKER_RAM_RUNTIME_SIZE + PBL_WORKER_HOST_STACK_SIZE)

#ifdef CONFIG_SOC_ESP32
/* The ESP32's upper DRAM starts after the two cores' ROM-reserved data. */
#ifdef CONFIG_ESP32_BT_RESERVE_MEMORY
/* Start after the last fixed controller allocation. Other usable banks are
 * assigned explicitly by the ESP32 linker fragment. */
#define PBL_RAM_START 0x3ffbdb60
#define PBL_RAM_SIZE (CONFIG_SRAM_BASE + CONFIG_SRAM_SIZE - PBL_RAM_START)
#else
#define PBL_RAM_SIZE CONFIG_SRAM_SIZE
#endif
#define PBL_PROCESS_RAM_START 0x3ffe4400
#else
#define PBL_RAM_SIZE (CONFIG_SRAM_SIZE - PBL_WORKER_RAM_SIZE - PBL_APP_RAM_SIZE)
#define PBL_PROCESS_RAM_START (__RAM_start__ + __RAM_size__)
#endif

#ifndef PBL_RAM_START
#define PBL_RAM_START CONFIG_SRAM_BASE
#endif

MEMORY
{
    /* CONFIG_FIRMWARE_OFFSET reserves room for the image header. */
    FLASH (rx) : ORIGIN = CONFIG_FLASH_BASE + CONFIG_FLASH_OFFSET + CONFIG_FIRMWARE_OFFSET,
                 LENGTH = CONFIG_FW_FLASH_SIZE - CONFIG_FIRMWARE_OFFSET

    RAM (xrw) : ORIGIN = PBL_RAM_START,
                LENGTH = PBL_RAM_SIZE
}

__FLASH_start__ = CONFIG_FLASH_BASE;
__FLASH_size__ = CONFIG_FLASH_SIZE;

__SRAM_size__ = CONFIG_SRAM_SIZE;

__RAM_start__ = ORIGIN(RAM);
__RAM_size__ = LENGTH(RAM);

__WORKER_RAM__ = PBL_PROCESS_RAM_START;
__WORKER_RAM_size__ = PBL_WORKER_RAM_SIZE;
__WORKER_RAM_end__ = __WORKER_RAM__ + __WORKER_RAM_size__;

__APP_RAM__ = __WORKER_RAM_end__;
__APP_RAM_size__ = PBL_APP_RAM_SIZE;
__APP_RAM_end__ = __APP_RAM__ + __APP_RAM_size__;

#ifdef CONFIG_SOC_ESP32
ASSERT(__APP_RAM_end__ <= 0x40000000, "ESP32 process memory exceeds upper DRAM");
#endif

REGION_ALIAS("REGION_ISR_STACK", RAM);
REGION_ALIAS("REGION_KERNEL_HEAP", RAM);

/* The process loader enforces eight-byte alignment on all segments. */
ASSERT(CONFIG_APP_RAM_2X_SEGMENT_SIZE % 8 == 0,
       "The app_segment size for the 2x app environment is not a multiple of eight bytes");
ASSERT(CONFIG_APP_RAM_3X_SEGMENT_SIZE % 8 == 0,
       "The app_segment size for the 3x app environment is not a multiple of eight bytes");
ASSERT(CONFIG_APP_RAM_4X_SEGMENT_SIZE % 8 == 0,
       "The app_segment size for the 4x app environment is not a multiple of eight bytes");
ASSERT(CONFIG_WORKER_RAM_SEGMENT_SIZE % 8 == 0,
       "The worker segment size is not a multiple of eight bytes");

/* Basic sanity check: the kernel needs at least 64k. */
ASSERT(PBL_RAM_SIZE >= 64K, "Kernel RAM is too small!")
