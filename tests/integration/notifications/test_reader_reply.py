# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Exercise reader replies against a simulated phone and a disposable native flash."""

import time

import pytest
from harness.helpers import notifications
from harness.helpers.phone import Inbox, send_raw
from harness.helpers.ui import Button

TIMELINE_ACTION = 0x2CB0
INVOKE = b"\x02"
RESULT = b"\x11"


@pytest.mark.requires_config("CONFIG_READER_TYPED_REPLY")
@pytest.mark.device_types("native")
def test_typed_reply(dut, ui):
    inbox = Inbox()
    phone = dut.protocol
    handle = phone.register_raw_inbound_handler(inbox)

    def tap(x, y):
        dut.prompt(f"touch tap {x} {y}")
        time.sleep(0.15)

    def type_hi():
        ui.press(Button.SELECT)
        ui.wait_idle()
        tap(287, 620)
        tap(358, 550)

    try:
        dut.prompt("app launch -69")
        ui.wait_idle()
        item = notifications.send(
            dut, "Meet at ten? " * 30, title="Book club", reply=True
        )
        ui.wait_idle()
        ui.press(Button.SELECT)
        ui.wait_idle()
        ui.press(Button.DOWN)
        ui.press(Button.SELECT)
        ui.wait_idle()
        type_hi()
        ui.press(Button.BACK)
        ui.wait_idle()
        assert not any(p.startswith(INVOKE) for p in inbox.received(TIMELINE_ACTION))

        type_hi()
        # The message pager's Next button occupies the keyboard's Send position.
        tap(409, 46)
        ui.wait_idle()
        tap(419, 758)
        ui.wait_idle()
        assert not any(p.startswith(INVOKE) for p in inbox.received(TIMELINE_ACTION))
        tap(240, 758)
        ui.wait_idle()
        tap(419, 758)
        reply = inbox.wait(TIMELINE_ACTION, lambda p: p.startswith(INVOKE))
        # Action 1, one Title attribute with the two bytes of the reply.
        assert reply == INVOKE + item.bytes + b"\x01\x01\x01\x02\x00Hi"
        send_raw(phone, TIMELINE_ACTION, RESULT + bytes(18))
        tap(419, 758)
        send_raw(phone, TIMELINE_ACTION, RESULT + item.bytes + b"\x01\x00")
        ui.wait_idle()
        tap(240, 669)  # Edit reply after the phone rejects it.
        ui.wait_idle()
        mark = inbox.mark()
        tap(419, 758)
        assert (
            inbox.wait(TIMELINE_ACTION, lambda p: p.startswith(INVOKE), since=mark)
            == reply
        )

        # No ACK. Timeout must never resend, even if Send is tapped twice.
        time.sleep(6.5)
        tap(419, 758)
        ui.press(Button.BACK)
        ui.wait_idle()
        tap(217, 550)  # Append t to the restored draft.
        mark = inbox.mark()
        tap(419, 758)
        edited = inbox.wait(TIMELINE_ACTION, lambda p: p.startswith(INVOKE), since=mark)
        assert edited == INVOKE + item.bytes + b"\x01\x01\x01\x03\x00Hit"
        send_raw(phone, TIMELINE_ACTION, RESULT + item.bytes + bytes(2))
        ui.wait_idle()
        assert [p for p in inbox.received(TIMELINE_ACTION) if p.startswith(INVOKE)] == [
            reply,
            reply,
            edited,
        ]
    finally:
        phone.unregister_endpoint(handle)
