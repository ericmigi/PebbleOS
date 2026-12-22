"""Generate portrait navigation strips with Pillow, in the panel's native byte order."""

from PIL import Image, ImageDraw, ImageFont
import numpy as np
from pathlib import Path

out = bytearray()
for words, size in [
    (["Type", "Read", "Draw", "Move", "Drive", "Play"], 23),
    (["Pen", "Eraser", "Clear"], 22),
    (["Drag to steer   /   Lift to stop"], 22),
]:
    im = Image.new("L", (540, 64))
    d = ImageDraw.Draw(im)
    for index, word in enumerate(words):
        x = (index + 0.5) * 540 / len(words)
        d.text(
            (x, 30),
            word,
            255,
            font=ImageFont.load_default(size=size),
            anchor="mm",
            stroke_width=0,
        )
    d.line((0, 62, 539, 62), 255, width=2)
    out.extend(np.packbits((np.asarray(im) > 105).T[::-1], axis=1).tobytes())
Path("ui.bin").write_bytes(out)
