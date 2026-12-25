"""Tile the captures of a run into one contact sheet: python sheet.py RUN_DIR [columns] [first] [count]"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw

run = Path(sys.argv[1])
columns, first, count = (int(v) for v in (sys.argv[2:] + ["4", "0", "20"][len(sys.argv) - 2:]))
shots = sorted(run.glob("*s.png"))[first:first + count]
w, h = 1920 // columns, 1080 // columns
sheet = Image.new("RGB", (columns * w, -(-len(shots) // columns) * h))
for i, path in enumerate(shots):
    x, y = i % columns * w, i // columns * h
    sheet.paste(Image.open(path).resize((w, h)), (x, y))
    ImageDraw.Draw(sheet).text((x + 6, y + 4), path.stem, fill=(255, 220, 0))
sheet.save(run / "sheet.png")
print(run / "sheet.png", len(shots), "shots")
