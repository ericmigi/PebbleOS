# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

import hashlib
import runpy
import subprocess
import sys
import unittest
from pathlib import Path
from tempfile import TemporaryDirectory
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools/libs/pbl-cli"))
from pbl.runners.core import RunnerConfig, RunnerError
from pbl.runners.esptool import EsptoolRunner, main

READER = b"\xff" * 44 + b"crosspoint" + bytes(4096 - 54)
STANDARD = b"\xff" * 4096


class FlashGuardTest(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.image = self.folder / "xteink_x4_pro-pebbleos.bin"
        self.image.write_bytes(bytes(0x8000) + STANDARD)
        self.table = READER
        self.cfg = RunnerConfig(
            board_dir="boards/xteink_x4_pro",
            soc="ESP32S3",
            bin_file=str(self.image),
            tty="test-port",
        )
        self.start_patch("pbl.runners.esptool._esptool", return_value="esptool")
        self.read = self.start_patch("subprocess.run", side_effect=self.read_table)
        self.write = self.start_patch("subprocess.check_call")

    def start_patch(self, name, **kwargs):
        mock = patch(name, **kwargs)
        self.addCleanup(mock.stop)
        return mock.start()

    def read_table(self, args, *, check):
        self.assertTrue(check)
        self.assertEqual(args[-4:-1], ["read-flash", "0x8000", "0x1000"])
        self.assertEqual(args[args.index("--port") + 1], "test-port")
        Path(args[-1]).write_bytes(self.table)

    def test_protect_installed_reader(self):
        for board in ("boox_picco", "xteink_x4_pro"):
            runner = EsptoolRunner(self.cfg._replace(board_dir=f"boards/{board}"))
            with self.assertRaisesRegex(RunnerError, "Reader layout"):
                runner.do_run("flash")
            args, _ = runner.console_command()
            with patch.object(sys, "argv", args[2:]), self.assertRaises(SystemExit):
                main()
        self.assertEqual(self.read.call_count, 4)
        self.write.assert_not_called()

    def test_protect_stock_picco_recovery(self):
        self.table = bytes(76) + b"safeboot" + bytes(4096 - 84)
        runner = EsptoolRunner(self.cfg._replace(board_dir="boards/boox_picco"))
        with self.assertRaisesRegex(RunnerError, "Picco recovery"):
            runner.do_run("flash")
        self.write.assert_not_called()

    def test_no_write_after_bad_read(self):
        self.table = b""
        with self.assertRaisesRegex(RunnerError, "Incomplete"):
            EsptoolRunner(self.cfg).do_run("run")
        self.read.side_effect = subprocess.CalledProcessError(1, "esptool")
        with self.assertRaises(RunnerError):
            EsptoolRunner(self.cfg).do_run("flash")
        self.write.assert_not_called()

    def test_reader_images_rejected_offline(self):
        for binary in (bytes(0x8000) + READER, bytes(0x20004) + b"PBLX4OTA0001"):
            self.image.write_bytes(binary)
            with self.assertRaisesRegex(RunnerError, "Reader image"):
                EsptoolRunner(self.cfg).do_run("flash")
        self.read.assert_not_called()
        self.write.assert_not_called()

    def test_standard_and_dry_run(self):
        self.table = STANDARD
        EsptoolRunner(self.cfg._replace(dry_run=True)).do_run("flash")
        self.read.assert_not_called()
        self.write.assert_not_called()
        EsptoolRunner(self.cfg).do_run("flash")
        self.read.assert_called_once()
        self.write.assert_called_once()
        self.assertIn("write-flash", self.write.call_args.args[0])

    def test_release_installer(self):
        pack = self.folder / "xteink_x4_pro-system_resources.pbpack"
        pack.write_bytes(b"resources")
        (self.folder / "SHA256SUMS").write_text(
            "".join(
                f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.name}\n"
                for p in (self.image, pack)
            )
        )
        script = ROOT / "extras/xteink/flash.py"
        argv = [
            str(script),
            "xteink_x4_pro",
            "--port",
            "test-port",
            "--assets",
            str(self.folder),
        ]
        with patch.object(sys, "argv", argv), self.assertRaises(SystemExit):
            runpy.run_path(str(script), run_name="__main__")
        self.read.assert_called_once()
