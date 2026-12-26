"""Packs recorded pipelines into the file that comes with the port.

    PLATINUM_RECORD_PIPELINES=new.rec python tools/harness/playthrough.py ...
    python tools/pack_pipelines.py new.rec [more.rec ...]

A run only records pipelines that the current file doesn't have, so new recordings are added to it.
Use --replace after a change to the format, when the old ones can't be read any more.
The records have the state of each pipeline and hashes of its shaders, but no code of the game.
"""
import argparse
import struct
import zlib
from pathlib import Path

MAGIC = b"PDRPACK1"
PACKED = Path(__file__).resolve().parent.parent / "runtime" / "src" / "port" / "pipelines.bin"


def split(data):
    place = 0
    while place + 4 <= len(data):
        size, = struct.unpack_from("<I", data, place)
        record = data[place + 4:place + 4 + size]
        if len(record) < size:
            break  # The game was closed while it wrote this one.
        yield record
        place += 4 + size


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("recordings", nargs="+", type=Path)
    parser.add_argument("--replace", action="store_true", help="don't keep the records of the current file")
    args = parser.parse_args()

    records = {}  # In the order of their first use, without doubles.
    if PACKED.exists() and not args.replace:
        records.update(dict.fromkeys(split(zlib.decompress(PACKED.read_bytes()[len(MAGIC) + 4:]))))
    kept = len(records)
    for path in args.recordings:
        records.update(dict.fromkeys(split(path.read_bytes())))

    data = b"".join(struct.pack("<I", len(record)) + record for record in records)
    PACKED.write_bytes(MAGIC + struct.pack("<I", len(data)) + zlib.compress(data, 9))
    print(f"{kept} records kept, {len(records) - kept} added: {PACKED.stat().st_size / 1024:.0f} KB")


if __name__ == "__main__":
    main()
