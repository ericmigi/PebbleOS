# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(touch.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_TMA525C tma525c.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_CST328 cst328.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_GT911 gt911.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_CST816 cst816/cst816.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_FT6236 ft6236.c)
pbl_library_sources_ifdef(CONFIG_TOUCH_QEMU qemu.c)
if(CONFIG_TOUCH_SDL)
  pbl_library_sources(sdl/touch_sdl.c)
  pbl_host_sources(sdl/touch_sdl_bottom.c)
endif()
pbl_library_sources_ifdef(CONFIG_TOUCH_SHELL shell.c)
pbl_library_sources_ifdef(CONFIG_BOARD_LILYGO_T5_S3_PRO t5.c)
if(T5_SCAN_LOG)   # calibration builds: touches in the t5scans log
  set_property(SOURCE touch.c APPEND PROPERTY COMPILE_OPTIONS -DT5_SCAN_LOG=1)
endif()
