# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_library()
pbl_library_sources(service.c)

if(CONFIG_X4_READER_OTA)
  set_source_files_properties(x4_entry.S PROPERTIES
    COMPILE_DEFINITIONS "RESOURCE_PACK=\"${PROJECT_BINARY_DIR}/system_resources.pbpack\""
    OBJECT_DEPENDS "${PROJECT_BINARY_DIR}/system_resources.pbpack")
  pbl_library_sources(x4_entry.S x4_selector.c x4_ota.c)
endif()
