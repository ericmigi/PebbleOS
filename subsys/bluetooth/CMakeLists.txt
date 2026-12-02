# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_add_subdirectory_ifdef(CONFIG_BT_ADV adv)
add_subdirectory(clients)
add_subdirectory(services)
pbl_add_subdirectory_ifdef(CONFIG_BT_PRF_STORE prf_store)

if(CONFIG_BT)
  file(GLOB sources CONFIGURE_DEPENDS *.c)
  if(NOT CONFIG_SERVICE_INDEX_RING)
    pbl_filter_sources(sources EXCLUDE index01.c)
  endif()
  pbl_library()
  pbl_library_sources(${sources})
  pbl_iterable_section(bt_bond)
  pbl_iterable_section(bt_pairing)
endif()
