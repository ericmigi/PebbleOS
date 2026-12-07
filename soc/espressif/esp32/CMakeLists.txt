# SPDX-License-Identifier: Apache-2.0

set(boot_address 0x40090000)
set(boot_stub ${CMAKE_CURRENT_BINARY_DIR}/boot_stub)
set(boot_header ${CMAKE_CURRENT_BINARY_DIR}/boot_header.S)
set(boot_packer ${PBL_BASE}/tools/cmake/esp32s3_boot_header.py)
pbl_linker_sources(memory iram.ld)
if(CONFIG_ESP32_BT_RESERVE_MEMORY)
  pbl_linker_sources(memory bt_ram.ld)
endif()
if(CONFIG_SAMSA)
  pbl_linker_sources(memory samsa_sram.ld)
endif()
add_custom_command(
  OUTPUT ${boot_header}
  BYPRODUCTS ${boot_stub}.elf ${boot_stub}.bin
  COMMAND ${CMAKE_ASM_COMPILER} -nostdlib -mtext-section-literals
          -Wl,-Ttext=${boot_address},-e,esp32_boot_start,--build-id=none
          ${CMAKE_CURRENT_SOURCE_DIR}/boot_stub.S -o ${boot_stub}.elf
  COMMAND ${CMAKE_OBJCOPY} -O binary -j .text ${boot_stub}.elf ${boot_stub}.bin
  COMMAND ${Python3_EXECUTABLE} ${boot_packer} ${boot_stub}.bin ${boot_header} ${boot_address} 0
  DEPENDS boot_stub.S ${boot_packer}
  VERBATIM
)
pbl_library()
pbl_include_directories(.)
pbl_library_sources(${boot_header} init.c intmatrix.c timer.c)
pbl_library_sources_ifdef(CONFIG_SOC_ESP32_IDLE_XTAL_2M idle.c)
pbl_library_sources_ifdef(CONFIG_CRC ../esp32s3/retained.c)
