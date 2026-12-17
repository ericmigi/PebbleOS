# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Protect the combined PebbleOS/CrossPoint boot layout from standard flashing."""

import subprocess
import tempfile
from pathlib import Path

_TABLE = 0x8000
_SIZE = 4096
_HELP = "See extras/xteink/reader/README.md for supported layouts."


def _protected_layout(table):
    # IDF entries are 32 bytes, with a 16-byte label at offset 12.
    for i in range(0, len(table), 32):
        label = table[i + 12 : i + 28].rstrip(b"\0")
        if label == b"crosspoint":
            return "Reader"
        if label == b"safeboot":
            return "Picco recovery"
    return None


def check_standard_flash(esptool, port, image, *, dry_run=False):
    with Path(image).open("rb") as f:
        f.seek(_TABLE)
        table = f.read(_SIZE)
        f.seek(0x20004)
        ota = f.read(12) == b"PBLX4OTA0001"
    if ota or _protected_layout(table):
        raise ValueError(f"Cannot install a Reader image as standard firmware. {_HELP}")
    if dry_run:
        return

    with tempfile.TemporaryDirectory() as folder:
        path = Path(folder) / "partitions.bin"
        subprocess.run(
            [
                *esptool,
                "--chip",
                "esp32s3",
                "--port",
                port,
                "read-flash",
                hex(_TABLE),
                hex(_SIZE),
                str(path),
            ],
            check=True,
        )
        installed = path.read_bytes()
    if len(installed) != _SIZE:
        raise ValueError("Incomplete partition table read. Refusing to flash.")
    if layout := _protected_layout(installed):
        raise ValueError(
            f"{layout} layout detected. Refusing to overwrite its boot image. {_HELP}"
        )
