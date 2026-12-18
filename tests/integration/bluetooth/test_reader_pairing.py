# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Confirm or reject a reader pairing using the e-ink touchscreen."""

import pytest
from harness.helpers.pairing import CONFIRM, FAILED, SUCCESS, WAITING
from harness.helpers.ui import Ui


@pytest.mark.requires_config(
    "CONFIG_BOARD_NATIVE_XTEINKX4PRO", "CONFIG_NIMBLE_HCI_UART"
)
@pytest.mark.device_types("native")
@pytest.mark.parametrize("accept", [False, True], ids=["decline", "confirm"])
def test_reader_touch_pairing(dut, watch, phones, accept):
    phone = phones(name="Pixel 7")
    pairing = phone.pair()
    code = pairing.number()
    shown = watch.wait(CONFIRM)
    assert watch.on_top()
    assert shown.device == phone.name
    assert shown.code == code
    Ui(dut).wait_idle()
    # Blank space in the action bar must never approve a pairing.
    dut.prompt("touch tap 442 225")
    assert watch.prompt() == shown
    dut.prompt(f"touch tap 442 {132 if accept else 664}")
    if accept:
        watch.wait(WAITING)
        Ui(dut).wait_idle()
        pairing.answer(True)
    assert pairing.result() == accept
    watch.wait(SUCCESS if accept else FAILED)
    Ui(dut).wait_idle()
    dut.prompt("touch tap 240 407")
    watch.wait()
    if accept:
        assert phone.watch_version() is not None
