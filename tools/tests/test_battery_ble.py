# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

import struct
import sys
import unittest
from pathlib import Path
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from battery_ble import GET_BYTES, RECORD, download, read_log, rows


def packet(msg):
    return struct.pack(">BHH", 0, len(msg), GET_BYTES) + msg


class BatteryBleTest(unittest.TestCase):
    def test_bank_rotation_after_clock_reset(self):
        old = RECORD.pack(200, 4100, 90, 1)
        new = RECORD.pack(100, 4000, 80, 2)
        self.assertEqual(
            list(rows([new + b"\xff" * 8, old + old])),
            [(200, 4100, 90, 1, 0)] * 2 + [(100, 4000, 80, 0, 1)],
        )
        self.assertEqual(list(rows([None, new])), [(100, 4000, 80, 0, 1)])

    def test_torn_record_still_fills_a_bank(self):
        old = RECORD.pack(200, 4100, 90, 1)
        torn = RECORD.pack(260, 0xFFFF, 0xFF, 0xFF)
        new = RECORD.pack(100, 4000, 80, 2)
        self.assertEqual(
            list(rows([new + b"\xff" * 8, old + torn])),
            [(200, 4100, 90, 1, 0), (100, 4000, 80, 0, 1)],
        )

    def test_wrong_reader_stops_before_download(self):
        ws = Mock()
        ws.recv.return_value = struct.pack(">BHH", 0, 120, 16) + b"\x01" + bytes(119)
        with self.assertRaisesRegex(ValueError, "serial"):
            download(ws, "123456789012")
        ws.send_binary.assert_called_once()

    def test_split_download(self):
        ws = Mock()
        ws.recv.side_effect = [
            packet(struct.pack(">BBBI", 1, 4, 0, 8)),
            packet(struct.pack(">BBI", 2, 4, 0) + b"abc"),
            packet(struct.pack(">BBI", 2, 4, 3) + b"defgh"),
        ]
        self.assertEqual(read_log(ws, b"batlog0", 4), b"abcdefgh")

    def test_missing_chunk(self):
        ws = Mock()
        ws.recv.side_effect = [
            packet(struct.pack(">BBBI", 1, 4, 0, 8)),
            packet(struct.pack(">BBI", 2, 4, 4) + b"efgh"),
        ]
        with self.assertRaisesRegex(ValueError, "out of order"):
            read_log(ws, b"batlog1", 4)

    def test_incremental_download(self):
        from unittest.mock import patch

        serial = "84C7BB7AF090"
        version = b"\x01".ljust(99, b"\0") + b"x4pro".ljust(9, b"\0") + serial.encode()
        first = RECORD.pack(100, 4000, 80, 0)
        second = RECORD.pack(160, 3990, 79, 0)
        header = b"\x02\xe5\0\0\0\0" + struct.pack("<BI", 6, 42)
        for reply, fallback in [
            (header + first + second, False),
            (header + second, True),
            (header + first + second[:-1], True),
            (header + first + second[:-1] + b"\x02", True),
            (header.replace(b"\xe5", b"\xe4") + first, True),
        ]:
            with (
                self.subTest(reply=reply),
                patch("battery_ble.secrets.randbits", return_value=42),
                patch(
                    "battery_ble.request", side_effect=[iter([version]), iter([reply])]
                ),
                patch(
                    "battery_ble.read_log", side_effect=[first + second, None]
                ) as read,
            ):
                self.assertEqual(
                    download(Mock(), serial, (100, 4000, 80, 0, 0)),
                    list(rows([first + second])),
                )
                self.assertEqual(read.call_count, 2 if fallback else 0)

    def test_sleep_stats(self):
        from unittest.mock import patch

        from battery_ble import sleep_stats

        token = struct.pack("<BI", 7, 42)
        fields = list(range(20))
        fields[0] = 1
        fields[16] = 19
        header = bytes.fromhex("02e600000000") + token
        with patch("battery_ble.secrets.randbits", return_value=42):
            ws = Mock()
            ws.recv.side_effect = [
                packet(header[:-1] + b"x"),
                packet(header + struct.pack("<20I", *fields)),
                packet(bytes.fromhex("02e400000000") + token),
                packet(header + b"bad"),
            ]
            stats = sleep_stats(ws)
            self.assertEqual(stats["timeouts"], 7)
            self.assertEqual(stats["latency"], 14)
            self.assertTrue(stats["ready"] and stats["idle_link"] and stats["cautious"])
            self.assertFalse(stats["usb"] or stats["frontlight"])
            self.assertTrue(sleep_stats(ws)["unsupported"])
            with self.assertRaisesRegex(ValueError, "invalid sleep"):
                sleep_stats(ws)
