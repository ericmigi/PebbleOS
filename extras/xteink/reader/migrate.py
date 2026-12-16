# SPDX-License-Identifier: Apache-2.0
"""Compact a full flash backup's original 8 MiB PFS for the 3 MiB Reader layout."""

import struct
import sys
from pathlib import Path

PAGE = 4096


def crc(data, bits, polynomial, initial):
    mask = 1 << bits
    value = initial
    for byte in data:
        value ^= byte << (bits - 8)
        for _ in range(8):
            value <<= 1
            if value & mask:
                value ^= mask | polynomial
    return value


def header_crc(page):
    data = bytearray(page[:24])
    data[2] = 255
    return crc(
        b"".join(data[i : i + 4][::-1] for i in range(0, 24, 4)),
        32,
        0x04C11DB7,
        0xFFFFFFFF,
    )


def compact(image):
    if len(image) != 0x1000000 or image[0x780000] == 0xE9:
        raise ValueError("Expected a pre-Reader 16 MiB ESP32-S3 backup")
    fs = image[0x780000:0xF80000]
    pages = {}
    for i in range(0, len(fs), PAGE):
        page = bytearray(fs[i : i + PAGE])
        if page[3] in (0xFF, 0xFE, 0xF4, 0xF8):
            continue
        if page[:2] != b"\x01\x50" or page[3] not in (0xFA, 0xF6):
            raise ValueError(f"Unexpected PFS header at page {i // PAGE}")
        if header_crc(page) != struct.unpack_from("<I", page, 24)[0]:
            raise ValueError(f"Header CRC failure at page {i // PAGE}")
        pages[i // PAGE] = page
    if not pages or len(pages) > (0x300000 - 0x20000) // PAGE:
        raise ValueError("Unexpected live page count or insufficient free space")
    mapping = {old: new for new, old in enumerate(pages)}
    visited = set()
    for root, head in pages.items():
        if head[3] != 0xFA:
            continue
        i = root
        while i != 0xFFFF:
            if i in visited or i not in pages or (i != root and pages[i][3] != 0xF6):
                raise ValueError(f"Invalid PFS chain at {i}")
            visited.add(i)
            page = pages[i]
            nxt = struct.unpack_from("<H", page, 22)[0]
            if nxt != 0xFFFF:
                if page[21] != crc(page[22:24][::-1], 8, 0x2F, 0):
                    raise ValueError("Invalid page link")
                struct.pack_into("<H", page, 22, mapping[nxt])
                page[21] = crc(page[22:24][::-1], 8, 0x2F, 0)
                struct.pack_into("<I", page, 24, header_crc(page))
            page[2] = 0xFC
            i = nxt
    if len(visited) != len(pages):
        raise ValueError("Orphaned PFS pages")
    list(pages.values())[-1][2] = 0xFE
    return b"".join(pages.values()).ljust(0x300000, b"\xff")


if __name__ == "__main__":
    data = compact(Path(sys.argv[1]).read_bytes())
    with Path(sys.argv[2]).open("xb") as output:
        output.write(data)
