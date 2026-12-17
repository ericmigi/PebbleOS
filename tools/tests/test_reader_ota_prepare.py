# SPDX-License-Identifier: Apache-2.0

import hashlib
import struct
import sys
import unittest
import zlib
from pathlib import Path
from tempfile import TemporaryDirectory

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from reader_ota_prepare import APP_OFFSET, ENTRY, META, prepare


class ProvisionTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        build = Path(temp.name)
        self.flash = bytearray(b"\xff" * 0x1000000)
        self.flash[:2] = b"\xe9\x04"
        resources = bytes(range(24))
        self.flash[0x300000:0x300018] = resources
        self.payload = b"\x06\x0b\0\0PBLX4OTA0001" + resources[:12] + bytes(128)
        (build / "pebbleos.bin").write_bytes(self.flash[:APP_OFFSET] + self.payload)
        (build / "system_resources.pbpack").write_bytes(resources)
        self.flash[0x9000:0x9004] = b"live"
        self.backup = build / "backup"
        self.key = build / "private" / "key"
        self.out = build / "out"
        self.args = self.backup, build, self.out, self.key

    def test_separate_records_and_no_boot_or_nvs(self):
        self.backup.write_bytes(self.flash)
        prepare(*self.args)
        self.assertEqual(self.backup.read_bytes(), self.flash)
        self.assertEqual(self.key.stat().st_mode & 0o777, 0o600)
        self.assertEqual(len(self.key.read_bytes()), 32)
        self.assertEqual(
            (self.out / "selector.bin").read_bytes(), self.flash[ENTRY:APP_OFFSET]
        )
        self.assertEqual((self.out / "slot-a.bin").read_bytes(), self.payload)
        data = (self.out / "record-a.bin").read_bytes()
        self.assertEqual(
            struct.unpack("<IIII32sII", data),
            (
                0x584F5441,
                1,
                len(self.payload),
                zlib.crc32(self.payload),
                hashlib.sha256(self.payload).digest(),
                zlib.crc32(data[:48]),
                0x41434B21,
            ),
        )

    def test_refuse_other_loader_resources_and_occupied_sectors(self):
        for offset in (0, 0x8000, 0x300000, 0x600000, META, META + 8192):
            with self.subTest(offset=offset):
                self.flash[offset] ^= 1
                self.backup.write_bytes(self.flash)
                with self.assertRaises(ValueError):
                    prepare(*self.args)
                self.assertFalse(self.key.exists())
                self.assertFalse(self.out.exists())
                self.flash[offset] ^= 1
