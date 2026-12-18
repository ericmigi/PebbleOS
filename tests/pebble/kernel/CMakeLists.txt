# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pbl_clar_test(test_interval_timer
  SOURCES
    pebble/kernel/util/interval_timer.c
    tests/fakes/fake_rtc.c
)

pbl_clar_test(test_kernel_applib_state
  SOURCES
    pebble/kernel/kernel_applib_state.c
)

pbl_clar_test(test_remote_input
  SOURCES
    pebble/kernel/remote_input.c
    pebble/kernel/input_buttons.c
    subsys/input/input.c
  DEFINES
    CONFIG_SERVICE_TOUCH
)

pbl_clar_test(test_rand
  MODULES rand
)

pbl_clar_test(test_keyboard_buttons
  SOURCES
    pebble/kernel/input_buttons.c
    subsys/input/input.c
  DEFINES
    CONFIG_BOARD_T_DECK_PRO
)

pbl_clar_test(test_picco_power_key
  SOURCES
    pebble/system/power_key.c
    subsys/input/input.c
  DEFINES
    CONFIG_READER_THREE_BUTTON
)
