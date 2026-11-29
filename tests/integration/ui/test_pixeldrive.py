# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

import re
import time

import pytest
from harness.helpers.ui import Button

pytestmark = pytest.mark.requires_config(
    "CONFIG_DISPLAY_UC8279_SIM", "CONFIG_DISPLAY_UC8279_PIXELDRIVE", "CONFIG_APPS_WATCH_MOTION"
)


def test_motion_to_launcher_scrubs_panel(dut, ui):
    assert dut.prompt(dut.command("app_launch", id=-103)) == ["OK"]
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        status = "\n".join(dut.prompt("epd pixeldrive"))
        if re.search(r"^[1-9]\d* scans carried a new submitted frame", status, re.MULTILINE):
            break
        time.sleep(0.1)
    else:
        pytest.fail(f"Motion never reached the panel: {status}")

    dut.prompt("epdsim reset")
    ui.press(Button.SELECT)
    ui.wait_idle()
    assert ui.top_window() == "Launcher Menu"
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        status = "\n".join(dut.prompt("epdsim"))
        if "1 clean refreshes drove every visible pixel" in status and (
            "pixels: 0 with planes apart, 0 short of their tone" in status
        ):
            break
        time.sleep(0.1)
    else:
        pytest.fail(f"Launcher never settled after Motion: {status}")
    assert "faults: 0 busy, 0 unpowered, 0 tables, 0 windows" in status
