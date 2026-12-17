# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

import hashlib
import io
import struct
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import reader_ota as ota

SERIAL = "0123456789AB"
VERSION = b"\1" + bytes(98) + b"x4pro\0\0\0\0" + SERIAL.encode()
HEADER = b"B" * 0x20000
APP = b"\x06\x0c\0\0PBLX4OTA0001" + bytes(range(256)) * 8
DIGEST = hashlib.sha256(APP).digest()
KEY = bytes(range(32))
# Independent OpenSSL vectors for the BEGIN and CONFIRM fixtures below.
BEGIN_TAG = bytes.fromhex(
    "918d5bfd56b4d2e134bc6023114aa7f6fff6e94804c3c66d31fdc7bffec4fa02"
)
CONFIRM_TAG = bytes.fromhex(
    "447c2d46561d020a5a294d6d02d130cdf6b665b05c3cba5b306806549422a1ae"
)


def packet(endpoint, msg, direction=0):
    return struct.pack(">BHH", direction, len(msg), endpoint) + msg


def reply(op, cookie, offset=0, error=0, digest=bytes(32), capacity=4096, slot=0):
    return packet(
        9000,
        b"\x02\xe4\0\0\0\0"
        + struct.pack("<BIBBII32s", op, cookie, error, slot, offset, capacity, digest),
    )


class ReaderOtaTest(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.path = Path(temp.name) / "pebbleos.bin"
        self.path.write_bytes(HEADER + APP)
        self.image = ota.load_image(self.path)
        self.ws = Mock()
        rng = patch.object(ota.secrets, "randbits", side_effect=range(1, 100))
        self.cookies = rng.start()
        self.addCleanup(rng.stop)

    def sent(self):
        return [call.args[0] for call in self.ws.send_binary.call_args_list]

    def test_required_key(self):
        for op in (ota.BEGIN, ota.CONFIRM):
            with self.assertRaisesRegex(ValueError, "OTA key"):
                ota.exchange(self.ws, op, DIGEST)
        self.ws.send_binary.assert_not_called()

    def test_cli_rejects_missing_key_before_connecting(self):
        for command in ("trial", "confirm"):
            args = [
                "reader_ota.py",
                "--port",
                "1",
                "--serial",
                SERIAL,
                command,
                str(self.path),
            ]
            with (
                patch.object(sys, "argv", args),
                patch("sys.stderr", new_callable=io.StringIO) as err,
                self.assertRaises(SystemExit) as failure,
            ):
                ota.main()
            self.assertEqual(failure.exception.code, 2)
            self.assertIn("--key", err.getvalue())

    def test_raw_key_file(self):
        path = self.path.with_suffix(".key")
        path.write_bytes(KEY)
        self.assertEqual(ota.load_key(path), KEY)
        for raw in (b"", KEY[:-1], KEY + b"\n", KEY.hex().encode()):
            path.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "32 raw bytes"):
                ota.load_key(path)

    def test_unauthorized_begin_stops_upload(self):
        self.ws.recv.side_effect = [
            packet(16, VERSION),
            reply(1, 1),
            reply(2, 2, error=7),
        ]
        with self.assertRaisesRegex(ValueError, "command 2 failed with status 7"):
            ota.run(self.ws, SERIAL, "trial", self.image, KEY)
        self.assertEqual(len(self.sent()), 3)

    def test_read_only_status(self):
        self.ws.recv.side_effect = [packet(16, VERSION), reply(1, 1)]
        ota.run(self.ws, SERIAL, "status")
        self.assertEqual(
            self.sent(),
            [packet(16, b"\0", 1), packet(8181, struct.pack("<BI", 1, 1), 1)],
        )

    def test_trial(self):
        self.ws.recv.side_effect = [
            packet(16, VERSION),
            reply(1, 1),
            reply(2, 2),
            packet(9000, b"unrelated"),
            reply(3, 999, error=1),
            reply(3, 3, 1024),
            reply(3, 4, 2048),
            reply(3, 5, len(APP)),
            reply(4, 6, len(APP)),
        ]
        with patch("sys.stderr", new_callable=io.StringIO) as progress:
            ota.run(self.ws, SERIAL, "trial", self.image, KEY)
        self.assertIn(f"{len(APP)}/{len(APP)} bytes (100.0%)", progress.getvalue())
        self.assertIn("ETA 0s", progress.getvalue())
        begin = struct.pack(
            "<I32s32s", len(APP), DIGEST, hashlib.sha256(HEADER).digest()
        )
        messages = [
            struct.pack("<BI", 1, 1),
            struct.pack("<BI", 2, 2) + begin + BEGIN_TAG,
            struct.pack("<BII", 3, 3, 0) + APP[:1024],
            struct.pack("<BII", 3, 4, 1024) + APP[1024:2048],
            struct.pack("<BII", 3, 5, 2048) + APP[2048:],
            struct.pack("<BI", 4, 6) + DIGEST,
        ]
        self.assertEqual(
            self.sent(),
            [packet(16, b"\0", 1)] + [packet(8181, msg, 1) for msg in messages],
        )

    def test_confirm_running_only(self):
        running = reply(1, 1, digest=DIGEST, slot=1)
        self.ws.recv.side_effect = [
            packet(16, VERSION),
            running,
            reply(5, 2, digest=DIGEST, slot=1),
        ]
        ota.run(self.ws, SERIAL, "confirm", self.image, KEY)
        self.assertEqual(
            self.sent()[-1],
            packet(8181, struct.pack("<BI", 5, 2) + DIGEST + CONFIRM_TAG, 1),
        )

    def test_confirm_wrong_hash(self):
        self.ws.recv.side_effect = [packet(16, VERSION), reply(1, 1)]
        with self.assertRaisesRegex(ValueError, "SHA256"):
            ota.run(self.ws, SERIAL, "confirm", self.image, KEY)
        self.assertEqual(len(self.sent()), 2)

    def test_identity_required(self):
        for msg in (VERSION[:-1], VERSION.replace(b"x4pro", b"picco"), VERSION[::-1]):
            with self.subTest(msg=msg):
                self.ws.reset_mock()
                self.ws.recv.return_value = packet(16, msg)
                with self.assertRaises(ValueError):
                    ota.run(self.ws, SERIAL, "trial", self.image, KEY)
                self.assertEqual(self.sent(), [packet(16, b"\0", 1)])

    def test_invalid_image(self):
        for raw in (
            APP,
            HEADER + APP[:48],
            HEADER + bytes(4) + APP[4:],
            HEADER + APP.replace(b"0001", b"0002"),
        ):
            self.path.write_bytes(raw)
            with self.assertRaisesRegex(ValueError, "0x20000"):
                ota.load_image(self.path)

    def test_boot_layout(self):
        base = self.path.with_suffix(".old")
        base.write_bytes(HEADER + b"other app")
        self.assertEqual(ota.load_image(self.path, base), self.image)
        base.write_bytes(b"!" + HEADER[1:] + APP)
        with self.assertRaisesRegex(ValueError, "layout"):
            ota.load_image(self.path, base)

    def test_too_large(self):
        self.ws.recv.side_effect = [packet(16, VERSION), reply(1, 1, capacity=100)]
        with self.assertRaisesRegex(ValueError, "capacity"):
            ota.run(self.ws, SERIAL, "trial", self.image, KEY)
        self.assertEqual(len(self.sent()), 2)

    def test_transfer_failure_never_requests_trial(self):
        for bad in (
            reply(3, 3, 1023),
            reply(3, 3, 1024, error=2),
            reply(3, 3, 1024, slot=1),
            packet(9000, b"\x02\xe4\0\0\0\0short"),
            b"",
        ):
            with self.subTest(bad=bad):
                ws = Mock()
                ws.recv.side_effect = [
                    packet(16, VERSION),
                    reply(1, 1),
                    reply(2, 2),
                    bad,
                ]
                self.cookies.side_effect = range(1, 10)
                with self.assertRaises((ValueError, ConnectionError)):
                    ota.run(ws, SERIAL, "trial", self.image, KEY)
                self.assertEqual(ws.send_binary.call_count, 4)


if __name__ == "__main__":
    unittest.main()
