# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Check the reader's default shortcuts on fresh native flash."""

import pytest
from harness.helpers.ui import Button


@pytest.mark.requires_config("CONFIG_PLATFORM_EINK")
@pytest.mark.device_types("native")
def test_watchface_up_opens_notifications(dut, ui):
    dut.prompt("app launch -69")
    ui.wait_idle()
    ui.press(Button.UP)
    ui.wait_idle()
    assert "app name: Notifications" in dut.prompt("app active")
    ui.press(Button.BACK)
    ui.wait_idle()
    assert "is watchface: 1" in dut.prompt("app active")


@pytest.mark.requires_config("CONFIG_BOARD_NATIVE_XTEINKX4PRO")
@pytest.mark.device_types("native")
def test_custom_up_survives_restart(dut, ui, restore_up):
    dut.prompt("app launch -7")
    ui.wait_idle()
    # Quick Launch, Tap Up, Apps, Settings on a fresh 480 × 800 reader.
    for x, y in [(216, 416), (209, 129), (185, 200), (185, 200)]:
        dut.prompt(f"touch tap {x} {y}")
        ui.wait_idle()
    dut.prompt("app launch -69")
    ui.wait_idle()
    ui.press(Button.UP)
    ui.wait_idle()
    assert "app name: Settings" in dut.prompt("app active")
    dut.reset()
    ui.wait_idle(timeout=30)
    dut.prompt("app launch -69")
    ui.wait_idle()
    ui.press(Button.UP)
    ui.wait_idle()
    assert "app name: Settings" in dut.prompt("app active")


def _write_up(dut, target, enabled=True):
    import struct
    from uuid import UUID

    from harness.helpers.blobdb import ENDPOINT, Command, Database, Status
    from harness.helpers.phone import Inbox, send_raw

    key = b"qlSingleClickUp"
    value = bytes([enabled]) + UUID(target).bytes
    header = struct.pack("<BHBB", Command.INSERT, 0x4300, Database.PREFS, len(key))
    inbox = Inbox()
    phone = dut.protocol
    handle = phone.register_raw_inbound_handler(inbox)
    try:
        send_raw(phone, ENDPOINT, header + key + struct.pack("<H", len(value)) + value)
        response = inbox.wait(ENDPOINT, lambda p: p[:2] == header[1:3])
        assert response[2] == Status.SUCCESS
    finally:
        phone.unregister_endpoint(handle)


@pytest.fixture
def restore_up(dut):
    yield
    _write_up(dut, "b2cae818-10f8-46df-ad2b-98ad2254a3c1")


@pytest.mark.requires_config("CONFIG_EINK_NO_HEALTH")
@pytest.mark.device_types("native")
@pytest.mark.parametrize("enabled", [True, False])
def test_old_health_shortcut_after_restart(dut, ui, restore_up, enabled):
    # Simulate an existing phone's stored Tap Up preference.
    _write_up(dut, "36d8c6ed-4c83-4fa1-a9e2-8f12dc941f8c", enabled)
    dut.reset()
    ui.wait_idle(timeout=30)
    dut.prompt("app launch -69")
    ui.wait_idle()
    ui.press(Button.UP)
    ui.wait_idle()
    expected = "app name: Notifications" if enabled else "is watchface: 1"
    assert expected in dut.prompt("app active")
