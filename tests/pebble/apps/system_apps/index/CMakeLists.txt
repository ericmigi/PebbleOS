# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_clar_test(test_index
  SOURCES
    pebble/applib/ui/animation_timing.c
    pebble/apps/system/index/index_codec.c
    pebble/apps/system/index/index_history.c
    pebble/apps/system/index/index_json.c
    pebble/apps/system/index/index_layout.c
    pebble/apps/system/index/index_motion.c
  DEFINES CONFIG_APP_INDEX=1
)
