"""Take many captures of a still scene and report which parts of the picture change.

    python flicker.py RUN_DIR [--count 24] [--wait 0.15]

Pause the game first. Prints the mean brightness of a grid of tiles for the captures that differ
from the median, and keeps those captures in RUN_DIR/flicker.
"""
import argparse
import subprocess
import sys
from pathlib import Path

import numpy as np
from PIL import Image

SEND = Path(__file__).with_name("send.py")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("run", type=Path)
    parser.add_argument("--count", type=int, default=24)
    parser.add_argument("--wait", default="0.15")
    parser.add_argument("--limit", type=float, default=0.12, help="relative change of a tile that counts")
    args = parser.parse_args()
    names = [f"flicker{i:02}" for i in range(args.count)]
    steps = [step for name in names for step in (f"shot={name}", f"+{args.wait}")]
    subprocess.run([sys.executable, str(SEND), str(args.run), *steps], check=True, stdout=subprocess.DEVNULL)

    out = args.run / "flicker"
    out.mkdir(exist_ok=True)
    for old in out.glob("*.png"):
        old.unlink()
    tiles = []
    for name in names:
        image = Image.open(args.run / f"{name}.png").convert("L")
        tiles.append(np.asarray(image.resize((16, 9), Image.BOX)).astype(float))
    tiles = np.array(tiles)
    median = np.median(tiles, axis=0)
    change = (tiles - median) / (median + 4)
    bad = 0
    for i, name in enumerate(names):
        file = args.run / f"{name}.png"
        count = int((np.abs(change[i]) > args.limit).sum())
        if count:
            bad += 1
            print(f"{name}: {count} of 144 tiles, from {change[i].min():+.2f} to {change[i].max():+.2f}")
            file.replace(out / file.name)
        else:
            file.unlink()
    print(f"{bad} of {args.count} captures differ")


if __name__ == "__main__":
    main()
