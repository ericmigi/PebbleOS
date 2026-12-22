"""Pack runs and literals from the benchmark layers for the firmware image."""

from pathlib import Path
import re


def encode(data):
    pos = 0
    for match in re.finditer(rb"(.)\1{2,129}", data, re.S):
        while pos < match.start():
            end = min(pos + 128, match.start())
            yield end - pos - 1
            yield from data[pos:end]
            pos = end
        yield 128 + len(match[0]) - 3
        yield data[pos]
        pos = match.end()
    while pos < len(data):
        block = data[pos : pos + 128]
        yield len(block) - 1
        yield from block
        pos += len(block)


if __name__ == "__main__":
    layers = Path("layers.bin").read_bytes()
    assert len(layers) == 1239616
    Path("layers.rle").write_bytes(bytes(encode(layers)))
