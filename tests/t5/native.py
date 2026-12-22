# SPDX-License-Identifier: Apache-2.0
"""Run the calibrated keyboard exercise against a disposable SDL reader."""

import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time


def exercise(binary, work):
    shot = work / "message.bmp"
    with (work / "console.log").open("w") as log:
        proc = subprocess.Popen(
            [binary, "-f", work / "flash.bin"],
            stdin=subprocess.PIPE,
            stdout=log,
            stderr=subprocess.STDOUT,
            env={**os.environ, "SDL_VIDEODRIVER": "dummy"},
            text=True,
        )

        def send(command, pause=0.064):
            print(command, file=proc.stdin, flush=True)
            time.sleep(pause)

        try:
            time.sleep(2)
            send("t5tap 35 20", 0.7)
            keys = {" ": (254, 923)}
            for row, letters in enumerate(("qwertyuiop", "asdfghjkl", "zxcvbnm")):
                for col, char in enumerate(letters):
                    keys[char] = (33 + row * 26 + col * 53, 683 + row * 79)
            # Offset each tap independently. Never send anything to an external service.
            for i, char in enumerate("hello pebble can you meet me for lunch"):
                x, y = keys[char]
                send(f"t5tap {x + (i * 7 % 29) - 18} {y + (i * 13 % 31) - 13}")
            send("t5tap 498 564", 0.8)
            send(f"sdlshot {shot}", 0.3)
            send("t5ink")
            send("t5demo play", 1.8)
            send("t5ink")
            send("t5tap 200 440", 2.1)
            send("t5ink", 0.3)
        finally:
            proc.terminate()
            try:
                proc.wait(3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
    text = (work / "console.log").read_text(errors="replace")
    assert re.findall(r"tab=(\w+)", text) == ["type", "play", "os"], text[-1600:]
    assert re.findall(r"errors=(\d+)", text) == ["0"] * 3, text[-1600:]
    assert "powered=0" in text.split("tab=os")[-1], text[-1600:]
    # Bottom-up 32-bit SDL BMP. Check just the local chat bubble, verified
    # visually to read "Hello pebble can you meet me for lunch" on two lines.
    bmp = shot.read_bytes()
    assert bmp[:2] == b"BM" and int.from_bytes(bmp[28:30], "little") == 32
    pixels = bmp[int.from_bytes(bmp[10:14], "little") :]
    assert len(pixels) == 540 * 960 * 4
    bubble = pixels[(960 - 510) * 2160 : (960 - 392) * 2160 : 4]
    assert (
        hashlib.sha256(bubble).hexdigest()
        == "9be35632abaf1fd485684bb4371c40f5c42213ec5fdcdec532e1a21df921a04e"
    )
    print("SDL sentence, playback interrupt, OS return and idle power passed")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir="/tmp") as folder:
        exercise(Path(sys.argv[1]).resolve(), Path(folder))
