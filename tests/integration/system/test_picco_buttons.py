# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Recover from disabling touch with only the Picco's three physical controls."""

import time

import pytest

POWER = 116
DOWN = 108


@pytest.mark.requires_config(
    "CONFIG_READER_THREE_BUTTON", "CONFIG_INPUT_SHELL", "CONFIG_TOUCH_SHELL"
)
@pytest.mark.device_types("native")
def test_restore_touch_after_restart(dut, ui):
    def key(code, duration=0.1):
        dut.prompt(f"input report key {code} 1")
        time.sleep(duration)
        dut.prompt(f"input report key {code} 0")

    def select():
        key(POWER, 0.9)
        ui.wait_idle()

    def move_down(count):
        for _ in range(count):
            key(DOWN)
            time.sleep(0.16)
        ui.wait_idle()

    dut.prompt("app launch -7")
    ui.wait_idle()
    dut.prompt("touch tap 230 555")  # Display
    ui.wait_idle()
    dut.prompt("touch tap 202 486")  # Touch
    ui.wait_idle()
    assert "users: 0" in dut.prompt("touch info")

    dut.reset()
    ui.wait_idle(timeout=30)
    dut.prompt("app launch -69")
    ui.wait_idle()
    assert "users: 0" in dut.prompt("touch info")
    key(POWER)
    ui.wait_idle()
    select()
    assert "app name: Settings" in dut.prompt("app active")
    move_down(6)  # Display
    select()
    move_down(4)  # Touch
    select()
    assert "users: 1" in dut.prompt("touch info")
