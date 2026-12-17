# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

"""Trial and confirm X4 Pro firmware over a forwarded CoreApp developer connection.

Use status again after reconnecting to the trial firmware. Confirm only after
checking that the new firmware works. Reset without confirming to roll back.
"""

import argparse
import hashlib
import hmac
import secrets
import struct
import sys
import time
from contextlib import closing
from pathlib import Path
from typing import NamedTuple

from battery_ble import GET_BYTES, VERSION, request

OTA = 8181
STATUS, BEGIN, DATA, TRIAL, CONFIRM = range(1, 6)
REPLY = struct.Struct("<BIBBII32s")
APP_OFFSET = 0x20000
CHUNK = 1024
ERRORS = {
    1: "invalid command, payload length, or transfer offset",
    2: "authentication failed, check the device key",
    3: "boot layout or resource pack differs from the installed build",
    4: "charge the reader to at least 25% before updating",
    5: "flash operation failed, check status before retrying",
    6: "image verification failed",
    7: "check the running slot and resolve any pending trial first",
}


class Status(NamedTuple):
    slot: int
    offset: int
    capacity: int
    digest: bytes


class Image(NamedTuple):
    app: bytes
    digest: bytes
    layout: bytes


def load_image(path, base=None):
    raw = path.read_bytes()
    app = raw[APP_OFFSET:]
    if len(app) <= 48 or app[0] & 0x3F != 6 or app[4:16] != b"PBLX4OTA0001":
        raise ValueError("expected an X4 Pro OTA pebbleos.bin with entry at 0x20000")
    header = raw[:APP_OFFSET]
    if base and base.read_bytes()[:APP_OFFSET] != header:
        raise ValueError("boot layout differs from --base")
    return Image(app, hashlib.sha256(app).digest(), hashlib.sha256(header).digest())


def identify(ws, serial):
    version = next(request(ws, VERSION, b"\0"))
    # The packed VersionsMessage has 9 hardware bytes followed by 12 serial bytes.
    if version[:1] != b"\x01" or version[99:108].rstrip(b"\0") != b"x4pro":
        raise ValueError("expected X4 Pro hardware")
    if len(serial) != 12 or version[108:120] != serial.encode("ascii"):
        raise ValueError("reader serial mismatch")


def load_key(path):
    with path.open("rb") as f:
        key = f.read(33)
    if len(key) != 32:
        raise ValueError("--key must contain exactly 32 raw bytes")
    return key


def exchange(ws, op, payload=b"", *, key=None):
    if op in (BEGIN, CONFIRM):
        if key is None or len(key) != 32:
            raise ValueError("missing or invalid OTA key")
        payload += hmac.digest(key, b"X4OTA1" + bytes([op]) + payload, "sha256")
    cookie = secrets.randbits(32)
    packet = struct.pack("<BI", op, cookie) + payload
    # CoreApp delivers the status object through the GetBytes decoder.
    for msg in request(ws, OTA, packet, response=GET_BYTES):
        if not msg.startswith(b"\x02\xe4\0\0\0\0"):
            continue
        msg = msg[6:]
        if len(msg) != REPLY.size:
            raise ValueError("invalid OTA reply length")
        opcode, token, error, *fields = REPLY.unpack(msg)
        if (opcode, token) != (op, cookie):
            continue
        state = Status(*fields)
        if error:
            raise ValueError(
                f"OTA command {op} failed with status {error} at {state.offset} "
                f"({ERRORS.get(error, 'unknown response')})"
            )
        if (
            state.slot not in (0, 1)
            or not state.capacity
            or state.offset > state.capacity
        ):
            raise ValueError("invalid OTA slot or size")
        return state


def upload(ws, state, image, key):
    size = len(image.app)
    if size > state.capacity:
        raise ValueError(f"{size} bytes exceed slot capacity {state.capacity}")
    begin = struct.pack("<I32s32s", size, image.digest, image.layout)
    ack = exchange(ws, BEGIN, begin, key=key)
    if ack != state._replace(offset=0):
        raise ValueError("unexpected OTA begin acknowledgement")
    start = last = time.monotonic()
    for offset in range(0, size, CHUNK):
        chunk = image.app[offset : offset + CHUNK]
        ack = exchange(ws, DATA, struct.pack("<I", offset) + chunk)
        sent = offset + len(chunk)
        if ack != state._replace(offset=sent):
            raise ValueError(f"unexpected OTA acknowledgement after {sent} bytes")
        now = time.monotonic()
        if now - last >= 5 or sent == size:
            rate = sent / max(now - start, 0.001)
            print(
                f"{sent}/{size} bytes ({sent / size:.1%}), {rate:.0f} B/s, "
                f"ETA {(size - sent) / rate:.0f}s",
                file=sys.stderr,
                flush=True,
            )
            last = now
    if exchange(ws, TRIAL, image.digest) != state._replace(offset=size):
        raise ValueError("unexpected trial acknowledgement, reconnect and check status")
    print(
        "Trial requested. Reconnect, run status, test the reader, then confirm with the same file."
    )


def run(ws, serial, command, image=None, key=None):
    identify(ws, serial)
    state = exchange(ws, STATUS)
    print(
        f"{serial} running slot {'AB'[state.slot]}, SHA256 {state.digest.hex()}, "
        f"offset {state.offset}, capacity {state.capacity}",
        flush=True,
    )
    if command == "trial":
        print(f"Trial SHA256 {image.digest.hex()}", flush=True)
        upload(ws, state, image, key)
    elif command == "confirm":
        if image.digest != state.digest:
            raise ValueError("running firmware SHA256 differs from this file")
        confirmed = exchange(ws, CONFIRM, image.digest, key=key)
        if confirmed.slot != state.slot or confirmed.digest != image.digest:
            raise ValueError("unexpected OTA confirmation")
        print("Confirmed running firmware.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--port", required=True, type=int, help="local forwarded CoreApp port"
    )
    parser.add_argument(
        "--serial", required=True, help="expected 12-character reader serial"
    )
    subs = parser.add_subparsers(dest="command", required=True)
    subs.add_parser(
        "status", help="show running slot and SHA256 without changing firmware"
    )
    for command in ("trial", "confirm"):
        sub = subs.add_parser(command)
        sub.add_argument(
            "--key",
            type=Path,
            required=True,
            metavar="FILE",
            help="reader OTA key (32 raw random bytes)",
        )
        sub.add_argument("image", type=Path, help="raw OTA-compatible pebbleos.bin")
        sub.add_argument(
            "--base", type=Path, help="compare boot layout with a previous pebbleos.bin"
        )
    args = parser.parse_args()
    import websocket

    try:
        image = key = None
        if args.command != "status":
            key = load_key(args.key)
            image = load_image(args.image, args.base)
        with closing(
            websocket.create_connection(f"ws://127.0.0.1:{args.port}/", timeout=15)
        ) as ws:
            run(ws, args.serial, args.command, image, key)
    except (OSError, ValueError, websocket.WebSocketException) as exc:
        parser.exit(1, f"OTA failed: {exc}\n")


if __name__ == "__main__":
    main()
