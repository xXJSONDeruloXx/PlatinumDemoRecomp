"""List the shaders of your own copy of the demo with their hashes and names.

    python shaders.py GAME_FOLDER [PATTERN]

Those of materials lie in the archives and are named by their path. Those of the engine's own passes
lie in the executable, which registers each under a name.
"""
import argparse
import re
import struct
from pathlib import Path

import earc
from guest import Image

SIGNATURE = b"OrbShdr"


def shader_hash(data, place):
    return struct.unpack_from("<Q", data, place + 16)[0]


def in_archives(game):
    for path in game.rglob("*.earc"):
        data = path.read_bytes()
        for name, size, stored, flags, offset in earc.entries(data):
            if name.endswith(".sb") and size:
                file = earc.unpack(data, size, stored, flags, offset)
                for match in re.finditer(SIGNATURE, file):
                    yield shader_hash(file, match.start()), name


def has_call(code, start, end):
    """Tells whether a function is called in between. Functions start at multiples of 16."""
    for place in range(start, end):
        if code[place] == 0xE8:
            target = place + 5 + struct.unpack_from("<i", code, place + 1)[0]
            if 0 <= target < len(code) and target % 16 == 0:
                return True
    return False


def in_executable(game):
    """Finds calls with the address of a shader in rsi and that of its name in rcx."""
    image = Image(game / "eboot.bin")
    start, size, _, _ = image.code
    code = image.read(start, size)
    loads = {b"\x48\x8d\x35": "shader", b"\x48\x8d\x0d": "name"}
    found = {}
    for match in re.finditer(rb"\x48\x8d[\x35\x0d]", code):
        place = match.start()
        target = start + place + 7 + struct.unpack_from("<i", code, place + 3)[0]
        found[place] = (loads[match.group()], target)
    last = {}
    for place, (kind, target) in sorted(found.items()):
        last[kind] = (place, target)
        other = last.get("name" if kind == "shader" else "shader")
        if not other or place - other[0] > 80 or has_call(code, other[0] + 7, place):
            continue
        shader, name = last["shader"][1], last["name"][1]
        text = image.text(name) if image.read(name, 1) else ""
        if image.read(shader, 4) != b"CSHD" or not re.fullmatch("[A-Za-z0-9_.]{6,}", text or ""):
            continue
        size, = struct.unpack("<I", image.read(shader + 12, 4))
        data = image.read(shader, size + 0x100)  # The size leaves out the first header.
        header = data.find(SIGNATURE)
        if header >= 0:
            yield shader_hash(data, header), text


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("game", type=Path)
    parser.add_argument("pattern", nargs="?", default="")
    args = parser.parse_args()
    names = {}
    for place in (in_executable, in_archives):
        for number, name in place(args.game):
            names.setdefault(number, set()).add(name)
    for number, group in sorted(names.items(), key=lambda item: min(item[1])):
        for name in sorted(group):
            if re.search(args.pattern, name):
                print(f"{number:016x} {name}")


if __name__ == "__main__":
    main()
