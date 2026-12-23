# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

# The ROM loads the trampoline in IRAM before the linked flash image is accessible.
set(boot_address 0x403c8000)
set(boot_stub ${CMAKE_CURRENT_BINARY_DIR}/boot_stub)
set(boot_header ${CMAKE_CURRENT_BINARY_DIR}/boot_header.S)
set(boot_packer ${PBL_BASE}/tools/cmake/esp32s3_boot_header.py)
math(EXPR flash_mmu_pages "${CONFIG_FLASH_SIZE} / 0x10000")
if(CONFIG_ESP32S3_SAMSA_SRAM2)
  pbl_linker_sources(memory samsa_sram.ld)
  set(cache_flags -DESP32S3_USE_SRAM2)
endif()
if(CONFIG_SOC_ESP32S3_MEMORY_80M)
  pbl_linker_sources(memory sram2.ld)
  list(APPEND cache_flags -DESP32S3_USE_SRAM2 -DDCACHE_WAYS=8 -DDCACHE_LINE=32 -DICACHE_WAYS=8)
endif()
if(CONFIG_CROSSPOINT_READER)
  if(NOT EXISTS "${CROSSPOINT_DIR}/bootloader.bin" OR NOT EXISTS "${CROSSPOINT_DIR}/firmware.bin")
    message(FATAL_ERROR "Build CrossPoint first and set CROSSPOINT_DIR to its PlatformIO output")
  endif()
  set(boot_packer ${PBL_BASE}/extras/xteink/reader/boot.py)
  set(reader_loader ${CROSSPOINT_DIR}/bootloader.bin)
  list(APPEND cache_flags -DCROSSPOINT_READER)
endif()
add_custom_command(
  OUTPUT ${boot_header}
  BYPRODUCTS ${boot_stub}.elf ${boot_stub}.bin
  COMMAND ${CMAKE_ASM_COMPILER} -DFLASH_MMU_PAGES=${flash_mmu_pages} ${cache_flags} -nostdlib -mtext-section-literals
          -Wl,-Ttext=${boot_address},-e,esp32s3_boot_start,--build-id=none
          ${CMAKE_CURRENT_SOURCE_DIR}/boot_stub.S -o ${boot_stub}.elf
  COMMAND ${CMAKE_OBJCOPY} -O binary -j .text ${boot_stub}.elf ${boot_stub}.bin
  COMMAND ${Python3_EXECUTABLE} ${boot_packer} ${boot_stub}.bin ${boot_header} ${boot_address} ${reader_loader}
  DEPENDS boot_stub.S ${boot_packer} ${reader_loader}
  VERBATIM
)

pbl_library()
pbl_include_directories(.)
pbl_library_sources(
  ${boot_header}
  init.c
  intmatrix.c
)
pbl_library_sources_ifdef(CONFIG_CRC retained.c)
pbl_library_sources_ifdef(CONFIG_SOC_ESP32S3_CORE1 core1.c)
pbl_library_sources_ifdef(CONFIG_SOC_ESP32S3_PSRAM psram.c)
if(CONFIG_BOARD_XTEINK_X4_PRO OR CONFIG_BOARD_T_DECK_PRO OR CONFIG_BOARD_LILYGO_T5_S3_PRO OR CONFIG_BOARD_BOOX_PICCO)
  pbl_library_sources(cpu_pll.c)
endif()
if(CONFIG_BOARD_XTEINK_X4_PRO OR CONFIG_BOARD_BOOX_PICCO)
  pbl_library_sources(power_off.c)
endif()
pbl_library_sources_ifdef(CONFIG_SOC_ESP32S3_LIGHT_SLEEP light_sleep.c)
