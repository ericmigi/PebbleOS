# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_clar_test(test_index
  SOURCES
    fw/applib/ui/animation_timing.c
    fw/apps/system/index/index_codec.c
    fw/apps/system/index/index_history.c
    fw/apps/system/index/index_json.c
    fw/apps/system/index/index_layout.c
    fw/apps/system/index/index_motion.c
  DEFINES CONFIG_APP_INDEX=1
)
