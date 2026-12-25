"""Name the function of the runtime at each address of a crash.

    python where.py ADDRESS... [--map build/PlatinumDemoRecomp.map]
"""
import argparse
import bisect
import re
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("addresses", nargs="+", type=lambda text: int(text, 16))
    parser.add_argument("--map", type=Path, default=Path(__file__).parents[2] / "build/PlatinumDemoRecomp.map")
    args = parser.parse_args()
    symbols = []
    for line in args.map.read_text(errors="replace").splitlines():
        match = re.match(" *[0-9a-f]{4}:[0-9a-f]{8} +([^ ]+) +([0-9a-f]{16}) ", line)
        if match:
            symbols.append((int(match[2], 16), match[1]))
    symbols.sort()
    for address in args.addresses:
        index = bisect.bisect_right(symbols, (address, chr(0x10FFFF))) - 1
        start, name = symbols[index]
        print(f"{address:x}  {name} + {address - start:#x}")


if __name__ == "__main__":
    main()
