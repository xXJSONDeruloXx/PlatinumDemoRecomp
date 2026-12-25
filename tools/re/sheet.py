"""Save the texture and the sprite rectangles of a menu sprite sheet: python sheet.py NAME.btex OUT.png

Reads NAME.btex and NAME.listb, which earc.py extracts from your own copy of the demo.
"""
import struct
import sys
from pathlib import Path

from PIL import Image, ImageDraw


BGRA8, BC3 = 0x48, 0x58


def untile(data, width, height, size):
    """Thin 8x8 tiles of pixels (or blocks) of this many bytes, row by row, with the pixels in Z order."""
    out = bytearray(width * height * size)
    for i in range(width * height):
        tile, inside = divmod(i, 64)
        x = sum((inside >> 2 * bit & 1) << bit for bit in range(3)) + tile % (width // 8) * 8
        y = sum((inside >> 2 * bit + 1 & 1) << bit for bit in range(3)) + tile // (width // 8) * 8
        out[(y * width + x) * size:(y * width + x + 1) * size] = data[i * size:(i + 1) * size]
    return bytes(out)


def main():
    path = Path(sys.argv[1])
    data = path.read_bytes()
    header = data.index(b"BTEX")
    width, height = struct.unpack_from("<HH", data, header + 0x20)
    start = header + 0x200
    if data[header + 0x2B] == BC3:
        columns, rows = (width // 4 + 7) & ~7, (height // 4 + 7) & ~7
        blocks = untile(data[start:start + columns * rows * 16], columns, rows, 16)
        image = Image.frombytes("RGBA", (columns * 4, rows * 4), blocks, "bcn", 3).crop((0, 0, width, height))
    else:
        image = Image.frombytes("RGBA", (width, height), untile(data[start:start + width * height * 4], width, height, 4),
                                "raw", "BGRA")
    image.save(sys.argv[2])

    scale = 3
    shown = Image.new("RGBA", image.size, (60, 80, 110, 255))
    shown.alpha_composite(image)
    shown = shown.resize((width * scale, height * scale), Image.LANCZOS)
    draw = ImageDraw.Draw(shown)
    for sprite, x, y, w, h in struct.iter_unpack("<Iffff", path.with_suffix(".listb").read_bytes()):
        draw.rectangle([x * scale, y * scale, (x + w) * scale, (y + h) * scale], outline="red")
        draw.text((x * scale + 2, y * scale + 1), str(sprite), fill="yellow")
    shown.convert("RGB").save(Path(sys.argv[2]).with_suffix(".sprites.png"))


if __name__ == "__main__":
    main()
