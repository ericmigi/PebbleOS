# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Check both visible dates on the 480 × 800 Timeline."""

import time
import uuid

import pytest
from harness.helpers.blobdb import Attribute, Database, ItemType, Layout, timeline_item
from harness.helpers.ui import Button
from libpebble2.protocol.blobdb import BlobStatus
from libpebble2.services.blobdb import BlobDBClient, SyncWrapper


@pytest.mark.requires_config("CONFIG_BOARD_NATIVE_XTEINKX4PRO")
@pytest.mark.device_types("native")
def test_open_tomorrow_and_return(dut, ui):
    db = BlobDBClient(dut.protocol)
    ids = []
    start = int(time.time())
    midnight = start - start % 86400
    try:
        dut.prompt("app launch -69")
        dut.prompt(f"time set {midnight + 12 * 3600}")
        for hour, title in [(20, "Late meeting"), (33, "Breakfast")]:
            key = uuid.uuid4()
            pin = timeline_item(
                key,
                ItemType.PIN,
                Layout.CALENDAR,
                midnight + hour * 3600,
                [(Attribute.TITLE, title), (Attribute.BODY, "Meet at the entrance")],
                parent_id=uuid.UUID("6c6c6fc2-1912-4d25-8396-3547d1dfac5b"),
                duration=30,
            )
            status = SyncWrapper(db.insert, Database.PINS, key, pin).wait()
            assert status == BlobStatus.Success
            ids.append(key)
        ui.wait_idle()
        ui.press(Button.DOWN)
        first = ui.wait_idle()
        assert ui.window_stack()[0] == "Timeline"
        dut.prompt("touch tap 190 573")
        tomorrow = ui.wait_idle()
        assert ui.window_stack()[0] == "Pin"
        ui.press(Button.BACK)
        ui.wait_idle()
        ui.press(Button.UP)
        restored = ui.wait_idle()
        assert ui.window_stack()[0] == "Timeline"
        # Ignore the FPS counter and compare both event rows.
        rows = (0, 100, 410, 760)
        assert restored.crop(rows) == first.crop(rows)
        dut.prompt("touch tap 190 170")
        today = ui.wait_idle()
        assert ui.window_stack()[0] == "Pin"
        assert today.crop(rows) != tomorrow.crop(rows)
    finally:
        dut.prompt("app launch -69")
        for key in ids:
            SyncWrapper(db.delete, Database.PINS, key).wait()
        dut.prompt(f"time set {int(time.time())}")
