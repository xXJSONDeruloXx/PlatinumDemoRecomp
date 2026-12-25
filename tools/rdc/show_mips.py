"""Put the levels saved by mips.py side by side in FOLDER/mips.png, on a logarithmic scale.

    python show_mips.py FOLDER
"""
import re
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

folder = Path(sys.argv[1])
levels = []
for file in folder.glob("*.raw"):
    slot, mip, width, height = map(int, re.match(r"in(\d+)_mip(\d+)_(\d+)x(\d+)", file.name).groups())
    values = np.fromfile(file, "<f4").reshape(height, width)
    grey = (np.log2(np.clip(values, 1e-5, 1)) / 16.61 + 1) * 255
    levels.append((slot, mip, Image.fromarray(grey.astype("u1")), file.stem))
slots = sorted({level[0] for level in levels})
sheet = Image.new("L", (800 * len(slots), 380 * (1 + max(level[1] for level in levels))))
for slot, mip, image, name in levels:
    corner = 800 * slots.index(slot), 380 * mip
    sheet.paste(image.resize((796, 376)), corner)
    ImageDraw.Draw(sheet).text((corner[0] + 5, corner[1] + 5), name, fill=255)
sheet.save(folder / "mips.png")
