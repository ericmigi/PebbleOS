# SPDX-License-Identifier: Apache-2.0
"""Prepare first-install X4 Pro OTA files offline from a verified USB flash backup."""

import argparse
import hashlib
import os
import secrets
import struct
import zlib
from pathlib import Path

from reader_ota import APP_OFFSET, load_image

META = 0xFA5000
SECTOR = 4096
ENTRY = 0x10000
CAPACITY = 0x1E0000


def record(app):
    header = struct.pack(
        "<IIII32s",
        0x584F5441,
        1,
        len(app),
        zlib.crc32(app),
        hashlib.sha256(app).digest(),
    )
    return header + struct.pack("<II", zlib.crc32(header), 0x41434B21)


def prepare(backup, build, output, key_path):
    flash = backup.read_bytes()
    binary = build / "pebbleos.bin"
    raw = binary.read_bytes()
    image = load_image(binary)
    resources = (build / "system_resources.pbpack").read_bytes()
    if len(flash) != 0x1000000 or flash[:2] != b"\xe9\x04":
        raise ValueError("expected a complete X4 Pro Reader flash backup")
    if flash[:0x9000] != raw[:0x9000] or raw[0x9000:ENTRY] != b"\xff" * 0x7000:
        raise ValueError("boot image or partition table mismatch")
    if (
        flash[0x300000 : 0x300000 + len(resources)] != resources
        or image.app[16:28] != resources[:12]
    ):
        raise ValueError("installed resource pack differs from this build")
    if flash[META : META + 3 * SECTOR] != b"\xff" * (3 * SECTOR):
        raise ValueError("OTA metadata sectors already occupied")
    if len(image.app) > CAPACITY or flash[0x600000:0x780000] != b"\xff" * 0x180000:
        raise ValueError("image too large or scratch in use")
    output.mkdir(mode=0o700, exist_ok=False)
    key_path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
    with os.fdopen(
        os.open(key_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "wb"
    ) as key:
        key.write(secrets.token_bytes(32))
    (output / "slot-a.bin").write_bytes(image.app)
    (output / "selector.bin").write_bytes(raw[ENTRY:APP_OFFSET])
    (output / "record-a.bin").write_bytes(record(image.app))
    print("Prepared slot A:", image.digest.hex())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("backup", "build", "output", "key"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    prepare(args.backup, args.build, args.output, args.key)
