# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

import re
import time

import pytest
from harness.helpers.ui import Button

pytestmark = pytest.mark.requires_config(
    "CONFIG_DISPLAY_UC8279_SIM", "CONFIG_DISPLAY_EPD_FAST", "CONFIG_APPS_WATCH_MOTION"
)


@pytest.mark.parametrize("long_run", [True, False], ids=["clean", "differential"])
def test_motion_to_launcher(dut, ui, long_run):
    status = "\n".join(dut.prompt("epdfast"))
    config = re.search(r"exit_clean=(\d+)", status)
    assert config, status
    threshold = int(config.group(1))
    assert threshold > 0
    if not long_run and threshold == 1:
        pytest.skip("This panel cleans after every motion burst")

    # Counters persist across app launches. Require new scans from Motion.
    dut.prompt("epdfast reset")
    assert dut.prompt(dut.command("app_launch", id=-103)) == ["OK"]
    deadline = time.monotonic() + 90
    status = ""
    while time.monotonic() < deadline:
        status = "\n".join(dut.prompt("epdfast"))
        cycle = re.search(r"since_clean=(\d+)", status)
        assert cycle, status
        scans = int(cycle.group(1))
        if (not long_run or scans >= threshold) and re.search(
            r"scans=[1-9]\d*", status
        ):
            break
        time.sleep(0.1)
    else:
        pytest.fail(f"Motion never reached the exit clean threshold: {status}")
    assert "err=0" in status

    dut.prompt("epdsim reset")
    ui.press(Button.SELECT)
    ui.wait_idle()
    assert ui.top_window() == "Launcher Menu"
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        status = "\n".join(dut.prompt("epdsim"))
        if long_run:
            settled = "1 clean refreshes drove every visible pixel" in status
        else:
            settled = re.search(r"refreshes: 0 clean, [1-9]\d* differential", status)
        if (
            settled
            and "pixels: 0 with planes apart" in status
            and "power off" in status
        ):
            break
        time.sleep(0.1)
    else:
        pytest.fail(f"Launcher never settled after Motion: {status}")
    assert (
        "faults: 0 busy, 0 unpowered, 0 tables, 0 windows, 0 held pixels driven"
        in status
    )
