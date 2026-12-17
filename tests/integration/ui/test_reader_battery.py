# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

import time
from pathlib import Path

import pytest
from harness.helpers.ui import Button
from PIL import Image

pytestmark = [
    pytest.mark.device_types("native"),
    pytest.mark.requires_config(
        "CONFIG_DISPLAY_UC8279_SIM",
        "CONFIG_APPS_WATCH_TICTOC_BW",
        "CONFIG_CHARGER_SIM",
        "CONFIG_READER_GREY",
        "CONFIG_TOUCH",
        "CONFIG_SHELL_NORMAL",
    ),
]


@pytest.mark.parametrize("launcher", [False, True], ids=["home", "apps"])
def test_battery_percent_waits_for_redraw(dut, ui, launcher):
    """A normal discharge sample must leave the idle panel powered down."""
    start = int(time.time()) // 60 * 60 + 5
    dut.prompt("app launch -69")
    dut.prompt(f"time set {start}")
    if launcher:
        ui.wait_idle()
        ui.press(Button.SELECT)
        assert ui.top_window() == "Launcher Menu"
    before = ui.wait_idle()
    try:
        dut.prompt("epdsim reset")
        dut.set_battery(87)
        ui.wait_idle()
        assert "batt_percent: 87%" in dut.prompt("battery status")
        assert "plane bytes 0, busy 0 ms, power off" in dut.prompt("epdsim")

        if launcher:
            ui.press(Button.DOWN)
            ui.press(Button.UP)
            gauge = (100, 120, 205, 153)
        else:
            dut.prompt(f"time set {start + 60}")
            gauge = (0, 0, 134, 70)
        after = ui.wait_idle()
        assert before.crop(gauge).tobytes() != after.crop(gauge).tobytes()
    finally:
        dut.set_battery(100)
        dut.prompt(f"time set {int(time.time())}")


def test_charging_during_low_battery_dialog(dut, ui):
    """Check the actual panel after the dialogs close, before the next tick."""
    start = int(time.time()) // 60 * 60 + 5
    dut.prompt("app launch -69")
    dut.prompt(f"time set {start}")
    panel = Path(dut.config.results_dir) / "battery.bmp"

    def wait_for_ink(box):
        deadline = time.monotonic() + 12
        while time.monotonic() < deadline:
            panel.unlink(missing_ok=True)
            dut.prompt(f"epdsim shot {panel.name}")
            with Image.open(panel) as image:
                if image.crop(box).convert("L").getextrema()[0] < 100:
                    return
            time.sleep(0.25)
        pytest.fail(f"Missing ink in {box} on {panel}")

    try:
        ui.wait_idle()
        dut.set_battery(10)
        wait_for_ink((170, 300, 310, 320))  # Warning gauge
        dut.set_battery(10, charging=True)
        wait_for_ink((144, 26, 161, 55))  # Home charging bolt
        assert "charging: YES" in dut.prompt("battery status")
    finally:
        dut.set_battery(100)
        dut.prompt(f"time set {int(time.time())}")
