"""Compose static layers in native scan order. Requires Pillow and NumPy."""

from PIL import Image, ImageDraw, ImageFont
import numpy as np
from pathlib import Path
import math

out = bytearray()


def page(title, number, height=960):
    global im, d
    im = Image.new("L", (540, height), 0)
    d = ImageDraw.Draw(im)
    if not title:
        return
    label((30, 43), "PEBBLE    /    INK LAB", 19, 1)
    label((510, 43), number, 19, 1, "ra")
    d.rectangle((30, 82, 509, 84), 255)
    label((27, 99), title, 49, 1)


def label(pos, s, sz, b=0, anchor="la"):
    d.text(
        pos, s, 255, font=ImageFont.load_default(size=sz), stroke_width=b, anchor=anchor
    )


def save():
    out.extend(np.packbits((np.asarray(im) > 112).T[::-1], axis=1).tobytes())


page("Pointer", "01   /   05")
for y in (240, 424, 608):
    for x in (57, 225, 393):
        d.rounded_rectangle(
            (x - 16, y - 22, x + 103, y + 99), radius=19, outline=255, width=3
        )
        cx = x + 44
        cy = y + 38
        if y == 240:
            d.ellipse((cx - 28, cy - 28, cx + 28, cy + 28), outline=255, width=5)
            d.line((cx, cy - 18, cx, cy, cx + 14, cy + 8), 255, 5)
        elif y == 424:
            d.line(
                (
                    cx - 31,
                    cy + 18,
                    cx - 12,
                    cy - 13,
                    cx + 12,
                    cy + 13,
                    cx + 22,
                    cy - 5,
                    cx + 33,
                    cy + 18,
                    cx - 31,
                    cy + 18,
                ),
                255,
                5,
            )
            d.ellipse((cx + 4, cy - 25, cx + 14, cy - 15), 255)
        else:
            for i, w in enumerate([53, 60, 39, 46]):
                d.rectangle(
                    (cx - 29, cy - 23 + 14 * i, cx - 29 + w, cy - 19 + 14 * i), 255
                )
label((29, 797), "Independent pixel updates", 26)
save()
page("Typing", "02   /   05")
lines = [
    "The old sailor",
    "took a seat by",
    "the window.",
    "",
    "Outside, the",
    "tide was turning.",
    "A ship appeared",
    "on the horizon.",
]
positions = []
for i, s in enumerate(lines):
    y = 222 + 66 * i
    for j in range(len(s) + 1):
        positions.append(
            (30 + int(d.textlength(s[:j], font=ImageFont.load_default(size=46))), y)
        )
    label((30, y), s, 46, 1)
label((30, 796), "Typed text   /   24 characters per second", 23)
save()
page("Treasure Island", "03   /   05")
label((30, 806), "R. L. Stevenson     /     Chapter 1", 23)
save()
page("", "", 2688)
words = """Squire Trelawney, Dr. Livesey, and the rest of these gentlemen having asked me to write down the whole particulars about Treasure Island, from the beginning to the end, keeping nothing back but the bearings of the island, and that only because there is still treasure not yet lifted, I take up my pen in the year of grace 17--, and go back to the time when my father kept the Admiral Benbow inn and the brown old seaman with the sabre cut first took up his lodging under our roof.
I remember him as if it were yesterday, as he came plodding to the inn door, his sea-chest following behind him in a hand-barrow--a tall, strong, heavy, nut-brown man, his tarry pigtail falling over the shoulder of his soiled blue coat, his hands ragged and scarred, with black, broken nails, and the sabre cut across one cheek, a dirty, livid white."""
y = 0
for p in words.splitlines():
    s = ""
    for w in p.split():
        if d.textlength(s + " " + w, font=ImageFont.load_default(size=36)) > 472:
            label((30, y), s, 36, 1)
            s = ""
            y += 49
        s = (s + " " + w).strip()
    label((30, y), s, 36, 1)
    y += 70
assert 1500 < y < 2688
save()
page("Coast road", "04   /   05")
d.ellipse((323, 213, 466, 356), 255)
for x in range(540):
    h = round(336 + 31 * math.sin(x / 46) + 17 * math.sin(x / 15) + 6 * math.cos(x / 4))
    d.line((x, h, x, 432), 255)
    for j in range(h + 12, 430):
        if (j + 2 * x) % 9 == 0 and x % 4 < 2:
            d.point((x, j), 0)
label((30, 819), "Real-time   /   1-bit graphics", 25)
save()
page("Optical test", "A   /   B")
for i, n in enumerate([1, 2, 3, 4, 5, 7]):
    label((36, 207 + i * 105), str(n), 43, 1)
    d.rectangle((97, 213 + i * 105, 444, 285 + i * 105), outline=255, width=2)
label((29, 847), "Scans per reversal", 22)
save()
page("Parallel ink II", "T5   /   S3")
label((28, 210), "84", 182, 2)
label((284, 334), "Hz target", 42)
d.rectangle((30, 457, 509, 459), 255)
label((30, 503), "Tap to replay", 47, 1)
label((30, 589), "Pointer    /    Typing", 32)
label((30, 643), "Scroll    /    Road    /    Gray", 32)
label((30, 769), "Hold to draw", 32, 1)
label((30, 833), "960 x 540     /     ED047TC1", 23)
save()
for caption in [
    "Threshold",
    "Bayer",
    "Blue noise",
    "Error diffusion",
    "Fast gray",
    "Auto LUT",
]:
    page("Light study", "05   /   05")
    label((30, 760), caption, 34, 1)
    save()
# Original monochrome test still. Smooth shading and a 16-step scale.
y, x = np.mgrid[0:512, 0:540]
v = 207 - 85 * y / 512 + 28 * np.cos(x / 100)
v = np.where(y > 310, 170 + (y - 310) * 0.58, v)
v -= 130 * np.exp(-((x - 290) ** 2 / 144**2 + (y - 364) ** 2 / 28**2))
for cx, cy, r in [(365, 246, 117), (173, 178, 152), (251, 360, 55)]:
    nx, ny = (x - cx) / r, (y - cy) / r
    nz = np.sqrt(np.maximum(0, 1 - nx * nx - ny * ny))
    light = np.maximum(0, 0.56 * nz - 0.56 * nx - 0.61 * ny)
    v = np.where(nz > 0, 15 + 213 * light + 34 * (1 - nz) ** 2 + 20 * light**18, v)
v = np.where((y > 439) & (y < 494), np.clip((x - 30) // 30, 0, 15) * 17, v)
v = np.where((x < 30) | (x >= 510) | ((y > 418) & (y <= 439)) | (y >= 494), 255, v)
out.extend(np.clip(v, 0, 255).astype("uint8").tobytes())
# Caster 2f714ab, rtl/noise.mem. See CASTER-LICENSE.
out.extend(bytes.fromhex(Path("dataref/noise.mem").read_text()))
Path("layers.bin").write_bytes(out)
Path("caret.h").write_text(
    "static const int caret[][2]={"
    + ",".join("{%d,%d}" % p for p in positions)
    + "};\n"
)
