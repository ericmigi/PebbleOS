# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Read a reader's battery log via a local CoreApp developer connection."""

import argparse
import csv
import itertools
import json
import secrets
import struct
import sys
import time
from contextlib import closing

VERSION = 16
GET_BYTES = 9000
RECORD = struct.Struct("<IHBB")


def request(ws, endpoint, payload, *, response=None):
    ws.send_binary(struct.pack(">BHH", 1, len(payload), endpoint) + payload)
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        packet = ws.recv()
        if not packet:
            raise ConnectionError("CoreApp closed the connection")
        if not isinstance(packet, bytes) or len(packet) < 5 or packet[0]:
            continue
        length, source = struct.unpack_from(">HH", packet, 1)
        if source == (endpoint if response is None else response):
            if len(packet) != 5 + length:
                raise ValueError("invalid Pebble packet length")
            yield packet[5:]
    raise TimeoutError("incomplete Pebble response")


def read_log(ws, name, transaction):
    data = bytearray()
    size = None
    payload = bytes([3, transaction, len(name)]) + name + b"\0"
    for msg in request(ws, GET_BYTES, payload):
        if len(msg) < 2 or msg[1] != transaction:
            continue
        if msg[0] == 1 and size is None:
            error, size = struct.unpack(">BI", msg[2:])
            if error == 3:
                return None
            if error or size % RECORD.size:
                raise ValueError(f"{name!r} GET_BYTES error {error}, size {size}")
        elif msg[0] == 2 and size is not None:
            if struct.unpack_from(">I", msg, 2)[0] != len(data):
                raise ValueError("battery log chunk out of order")
            data.extend(msg[6:])
        else:
            raise ValueError("unexpected GET_BYTES response")
        if len(data) == size:
            return data
        if len(data) > size:
            raise ValueError("oversized battery log")


def rows(files):
    # The full bank precedes the active bank. RTC resets can reorder timestamps.
    banks = []
    for data in files:
        if data is None:
            continue
        records = []
        full = True
        for utc, mv, percent, flags in RECORD.iter_unpack(data):
            if utc == 0xFFFFFFFF and mv == 0xFFFF:
                full = False
                break
            if percent <= 100 and flags <= 3:
                records.append((utc, mv, percent, flags & 1, flags >> 1))
        if records:
            # A torn write consumes a slot even when its fields are invalid.
            banks.append((full, records))
    if not banks:
        raise ValueError("no battery samples available on this firmware")
    if len(banks) == 2 and all(full for full, _ in banks):
        banks.sort(key=lambda bank: bank[1][0][0])
    for _, records in sorted(banks, key=lambda bank: not bank[0]):
        yield from records


def recent(ws, after):
    token = struct.pack("<BI", 6, secrets.randbits(32))
    for msg in request(ws, 8181, token, response=GET_BYTES):
        if msg[6:11] != token:
            continue
        # Older OTA builds return an invalid-command status on transaction 0xe4.
        data = msg[11:]
        if (
            msg[:6] != b"\x02\xe5\0\0\0\0"
            or not 0 < len(data) <= 128
            or len(data) % RECORD.size
        ):
            return None
        samples = []
        for utc, mv, percent, flags in RECORD.iter_unpack(data):
            if percent > 100 or flags > 3 or mv == 0xFFFF:
                return None
            samples.append((utc, mv, percent, flags & 1, flags >> 1))
        if samples.count(after) != 1:
            return None
        tail = samples[samples.index(after) :]
        if any(row[4] or row[0] <= prev[0] for prev, row in itertools.pairwise(tail)):
            return None
        return tail


SLEEP_FIELDS = [
    "version",
    "uptime_ms",
    "sleep_ms",
    "wakes",
    "rejects",
    "faults",
    "disconnects",
    "timeouts",
    "last_reason",
    "last_drop_ms",
    "retries",
    "late",
    "stalled",
    "interval",
    "latency",
    "reset_cause",
    "flags",
    "wait_ms",
    "radio_windows",
    "max_sleep_us",
]


def sleep_stats(ws):
    token = struct.pack("<BI", 7, secrets.randbits(32))
    for msg in request(ws, 8181, token, response=GET_BYTES):
        if msg[6:11] != token:
            continue
        if msg[:6] == bytes.fromhex("02e400000000"):
            return {"unsupported": True}
        if msg[:6] != bytes.fromhex("02e600000000") or len(msg) != 11 + 4 * len(
            SLEEP_FIELDS
        ):
            raise ValueError("invalid sleep diagnostics packet")
        stats = dict(
            zip(SLEEP_FIELDS, struct.unpack_from("<20I", msg, 11), strict=True)
        )
        if stats["version"] != 1:
            raise ValueError("unknown sleep diagnostics version")
        for bit, name in enumerate(
            ("ready", "idle_link", "frontlight", "usb", "cautious")
        ):
            stats[name] = bool(stats["flags"] & (1 << bit))
        return stats


def download(ws, serial, after=None, diagnostics=None):
    version = next(request(ws, VERSION, b"\0"))
    # Packed VersionsMessage.serial_number follows both firmware metadata blocks.
    if (
        len(serial) != 12
        or version[:1] != b"\x01"
        or version[108:120] != serial.encode("ascii")
    ):
        raise ValueError("reader serial mismatch")
    if diagnostics is not None and version[99:108].rstrip(b"\0") == b"x4pro":
        diagnostics.update(sleep_stats(ws))
    if after and version[99:108].rstrip(b"\0") == b"x4pro":
        tail = recent(ws, after)
        if tail:
            return tail
    tx = secrets.randbelow(255)
    return list(rows([read_log(ws, b"batlog0", tx), read_log(ws, b"batlog1", tx + 1)]))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--port", type=int, required=True, help="local forwarded CoreApp port"
    )
    parser.add_argument(
        "--serial", required=True, help="expected 12-character reader serial"
    )
    parser.add_argument(
        "--after",
        type=lambda s: tuple(map(int, s.split(","))),
        help="include this previous CSV row and newer samples, falling back to full history",
    )
    parser.add_argument(
        "--diagnostics", help="append X4 Pro sleep and BLE stats as JSON lines"
    )
    args = parser.parse_args()
    if args.after is not None and len(args.after) != 5:
        parser.error("--after requires utc,mv,percent,usb,boot")
    import websocket

    with closing(
        websocket.create_connection(f"ws://127.0.0.1:{args.port}/", timeout=15)
    ) as ws:
        stats = {} if args.diagnostics else None
        samples = download(ws, args.serial, args.after, stats)
    if stats:
        stats.update(
            host_utc=int(time.time()),
            serial=args.serial,
            sample_utc=samples[-1][0],
            mv=samples[-1][1],
            percent=samples[-1][2],
        )
        with open(args.diagnostics, "a", encoding="utf-8") as log:
            print(json.dumps(stats), file=log)
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(("utc", "mv", "percent", "usb", "boot"))
    writer.writerows(samples)


if __name__ == "__main__":
    main()
