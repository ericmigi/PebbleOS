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
