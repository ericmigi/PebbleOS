# SPDX-License-Identifier: Apache-2.0
"""Pack the Pebble trampoline and IDF second stage into one S3 ROM image."""

import hashlib
import struct
import sys
from functools import reduce
from operator import xor
from pathlib import Path


def pack(stub, address, loader):
    if loader[:2] != b"\xe9\x03" or loader[12] != 9 or loader[23] != 1:
        raise ValueError("Expected a three-segment ESP32-S3 bootloader with SHA256")
    if hashlib.sha256(loader[:-32]).digest() != loader[-32:]:
        raise ValueError("Corrupt IDF bootloader")
    header = bytearray(loader[:24])
    entry = struct.unpack_from("<I", header, 4)[0]
    marker = struct.pack("<I", 0xDEADBEEF)
    if stub.count(marker) != 1:
        raise ValueError("Missing reader entry literal")
    stub = stub.replace(marker, struct.pack("<I", entry))
    stub += bytes(-len(stub) % 4)
    header[1] += 1
    struct.pack_into("<I", header, 4, address)
    offset = 24
    checksum = 0xEF
    for _ in range(loader[1]):
        target, size = struct.unpack_from("<II", loader, offset)
        if target < address + len(stub) and address < target + size:
            raise ValueError("Bootloader overlaps Pebble trampoline")
        offset += 8
        checksum = reduce(xor, loader[offset : offset + size], checksum)
        offset += size
    image = header + loader[24:offset] + struct.pack("<II", address, len(stub)) + stub
    image.extend(bytes((15 - len(image)) % 16))
    image.append(reduce(xor, stub, checksum))
    image.extend(hashlib.sha256(image).digest())
    if len(image) > 0x8000:
        raise ValueError("Boot image exceeds partition table offset")
    image.extend(b"\xff" * (0x8000 - len(image)))
    # ESP-IDF reads its table from 0x8000. NVS occupies the gap before .reset.
    table = b"".join(
        struct.pack("<HBBII16sI", 0x50AA, kind, subtype, start, size, name, 0)
        for kind, subtype, start, size, name in (
            (1, 2, 0x9000, 0x7000, b"nvs"),
            (0, 0, 0x780000, 0x500000, b"crosspoint"),
        )
    )
    image.extend(table + b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(table).digest())
    image.extend(b"\xff" * (0x10000 - len(image)))
    return image


if __name__ == "__main__":
    stub, output, address, loader = sys.argv[1:]
    data = pack(Path(stub).read_bytes(), int(address, 0), Path(loader).read_bytes())
    target = Path(output).with_suffix(".bin")
    target.write_bytes(data)
    Path(output).write_text(f'.section .boot_header, "a"\n.incbin "{target}"\n')
