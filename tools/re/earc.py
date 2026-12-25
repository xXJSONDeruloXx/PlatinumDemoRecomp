"""List or extract an archive of your own copy of the demo.

    python earc.py ARCHIVE [PATTERN]              list the files whose path matches a regular expression
    python earc.py ARCHIVE PATTERN --to FOLDER    extract them
"""
import argparse
import re
import struct
import zlib
from pathlib import Path

COMPRESSED = 2


def entries(data):
    magic, _, count, _, table = struct.unpack_from("<4sIIII", data)
    if magic != b"CRAF":
        raise SystemExit("not an archive of the engine")
    for i in range(count):
        _, size, stored, flags, _, offset, path = struct.unpack_from("<QIIIIQI", data, table + 40 * i)
        yield data[path:data.index(b"\0", path)].decode(), size, stored, flags, offset


def unpack(data, size, stored, flags, offset):
    raw = data[offset:offset + stored]
    if not flags & COMPRESSED:
        return raw
    out, place = b"", 0
    while len(out) < size:  # Chunks of their own, each at a multiple of 4.
        packed, plain = struct.unpack_from("<II", raw, place)
        out += zlib.decompress(raw[place + 8:place + 8 + packed])
        place = (place + 8 + packed + 3) & ~3
    return out


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("archive", type=Path)
    parser.add_argument("pattern", nargs="?", default="")
    parser.add_argument("--to", type=Path)
    args = parser.parse_args()
    data = args.archive.read_bytes()
    for path, size, stored, flags, offset in entries(data):
        if not re.search(args.pattern, path):
            continue
        print(f"{size:10} {flags:3x} {path}")
        if args.to:
            out = args.to / Path(path).name
            out.parent.mkdir(parents=True, exist_ok=True)
            out.write_bytes(unpack(data, size, stored, flags, offset))


if __name__ == "__main__":
    main()
