# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_clar_test(test_index
  SOURCES
    fw/apps/system/index/index_codec.c
    fw/apps/system/index/index_json.c
    fw/apps/system/index/index_layout.c
  DEFINES CONFIG_APP_INDEX=1
)
