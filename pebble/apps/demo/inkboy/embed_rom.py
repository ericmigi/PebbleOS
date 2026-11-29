"""Embed the InkBoy component's CC0 diagnostic ROM as read-only firmware data."""

from pathlib import Path
import sys

source, output = map(Path, sys.argv[1:3])
rom = source.read_bytes()
assert len(rom) == 32768 and rom[0x134:0x13C] == b"EINKDEMO"
lines = [", ".join(f"0x{byte:02x}" for byte in rom[i : i + 16]) for i in range(0, len(rom), 16)]
output.write_text(",\n".join(lines) + "\n")
