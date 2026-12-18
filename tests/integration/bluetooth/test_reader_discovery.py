# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Check the advertising policy on the native reader's unpaired controller."""

import time

import pytest
from harness.helpers.ui import Button


@pytest.mark.requires_config("CONFIG_BOARD_NATIVE_XTEINKX4PRO")
@pytest.mark.device_types("native")
def test_reader_discovery(dut, ui):
    def wait_interval(ms, timeout):
        expected = f"discovery, requested interval {ms} ms"
        deadline = time.monotonic() + timeout
        while expected not in (status := dut.prompt("bt advertising")):
            assert time.monotonic() < deadline, (expected, status)
            time.sleep(0.5)

    dut.prompt("app launch -7")
    ui.wait_idle()
    # Bluetooth is the first Settings row. Opening it takes a second
    # pairability reference while the unpaired device remains discoverable.
    # The fast window starts on entry, before screenshot polling and Back.
    opened = time.monotonic()
    ui.press(Button.SELECT)
    ui.wait_idle()
    wait_interval(20, 4)
    # Pairing help used to be part of the airplane toggle's hit area.
    dut.prompt("touch tap 224 205")
    ui.wait_idle()
    assert "discovery, requested interval 20 ms" in dut.prompt("bt advertising")
    ui.press(Button.BACK)
    ui.wait_idle()
    time.sleep(max(0, opened + 20 - time.monotonic()))
    assert "discovery, requested interval 20 ms" in dut.prompt("bt advertising")
    wait_interval(1022, 13)
    ui.press(Button.SELECT)
    wait_interval(20, 4)
    ui.wait_idle()
    ui.press(Button.BACK)
    ui.wait_idle()
    ui.press(Button.BACK)
