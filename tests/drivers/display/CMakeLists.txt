# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_clar_test(test_epd_fast_plan
  SOURCES
    drivers/display/epd_fast_plan.c
  INCLUDES
    drivers/display
)

pbl_clar_test(test_ssd2677
  INCLUDES
    drivers/display
)
