pbl_library()

set(core "${INKBOY_GAMEBOY_DIR}/src/gb_core")
set(rom "${INKBOY_GAMEBOY_DIR}/tests/fixtures/eink_demo.gb")
if(NOT EXISTS "${core}/gb_emulator.c" OR NOT EXISTS "${rom}")
  message(FATAL_ERROR "Set INKBOY_GAMEBOY_DIR to InkBoy's esp32-gameboy component")
endif()

set(inc "${CMAKE_CURRENT_BINARY_DIR}/inkboy_rom.inc")
add_custom_command(OUTPUT "${inc}"
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/embed_rom.py" "${rom}" "${inc}"
  DEPENDS "${rom}" embed_rom.py
  VERBATIM)

pbl_library_include_directories("${core}" "${CMAKE_CURRENT_BINARY_DIR}")
pbl_library_sources(inkboy.c emulator.c "${core}/vendor/minigb_apu/minigb_apu.c" "${inc}")
set_source_files_properties(emulator.c "${core}/vendor/minigb_apu/minigb_apu.c" PROPERTIES
                            COMPILE_OPTIONS "-O3;-Wno-unused-label;-Wno-unused-function;-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-sign-compare")
set_source_files_properties("${core}/vendor/minigb_apu/minigb_apu.c" PROPERTIES
                            COMPILE_DEFINITIONS MINIGB_APU_AUDIO_FORMAT_S16SYS)
