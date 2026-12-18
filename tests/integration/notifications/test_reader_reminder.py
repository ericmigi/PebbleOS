# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Exercise the offline reminder app on disposable native flash."""

import time

import pytest
from harness.helpers.ui import Button


@pytest.mark.requires_config("CONFIG_READER_TYPED_REPLY")
@pytest.mark.device_types("native")
def test_typed_reminder(dut, ui):
    def tap(x, y):
        dut.prompt(f"touch tap {x} {y}")
        time.sleep(0.2)

    dut.prompt("app launch -90")
    ui.wait_idle()
    assert "app name: Reminder" in dut.prompt("app active")
    tap(287, 620)
    tap(358, 550)
    tap(414, 747)
    ui.wait_idle()
    ui.press(Button.BACK)
    ui.wait_idle()
    ui.press(Button.SELECT)  # The draft must still be nonempty.
    ui.wait_idle()
    tap(218, 326)  # Five minutes.
    ui.wait_idle()
    start = int(time.time())
    try:
        dut.prompt(f"time set {start}")
        tap(410, 43)  # Set.
        ui.wait_idle()
        tap(410, 43)  # Done.
        ui.wait_idle()
        assert "app name: Reminder" not in dut.prompt("app active")
        assert "Notification Window" not in ui.modal_stack()
        # Use the shell for the rest of the test. Protocol input reconnects the phone.
        for connection in dut.connections:
            connection.end_protocol_session()

        def wait_modal(name, present=True):
            deadline = time.monotonic() + 12
            while (name in ui.modal_stack()) != present:
                assert time.monotonic() < deadline, f"{name} present={present} expected"
                time.sleep(0.25)

        def click(button):
            dut.prompt(f"button click {int(button)}")
            time.sleep(0.35)

        dut.prompt(f"time set {start + 298}")
        wait_modal("Notification Window")
        click(Button.SELECT)
        wait_modal("Action Menu")
        click(Button.DOWN)
        click(Button.SELECT)  # Postpone.
        click(Button.SELECT)  # In 15 minutes.
        wait_modal("Notification Window", False)
        wait_modal("Action Result", False)
        dut.prompt(f"time set {start + 1199}")
        wait_modal("Notification Window")
        click(Button.SELECT)
        wait_modal("Action Menu")
        click(Button.SELECT)  # Complete.
        wait_modal("Notification Window", False)
        wait_modal("Action Result", False)
        dut.prompt(f"time set {start + 2100}")
        time.sleep(1)
        assert "Notification Window" not in ui.modal_stack()
    finally:
        dut.prompt(f"time set {int(time.time())}")
