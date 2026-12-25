"""Record the yaw and pitch of the player's camera in the running game.

    python camera.py RUN_DIR PID [--steps "+0.5 mouse=300,0*0.5 +1"] [--fields 2aac,64c0:i,2a4c:b]

--steps is what send.py does meanwhile. The script prints a line whenever something changed. More
members of the camera are named by their offset, as a float or with :i or :b for whole numbers.
"""
import argparse
import ctypes
import re
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

import numpy as np

from angles import SEND, kernel, snapshot

VTABLES = (0x30438E0,)  # The camera behind the player.


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("run", type=Path)
    parser.add_argument("pid", type=int)
    parser.add_argument("--steps", default="+0.5 mouse=300,0*0.5 +1")
    parser.add_argument("--fields", default="")
    parser.add_argument("--rate", type=float, default=20)
    args = parser.parse_args()
    process = kernel.OpenProcess(0x0410, False, args.pid)
    if not process:
        sys.exit("cannot open the process")
    log = (args.run / "stdout.log").read_bytes()
    base = int(re.search(rb"Loading module eboot.bin to 0x([0-9a-f]+)", log)[1], 16)
    memory = snapshot(process, 0x5000000000, 0x42000000).view(np.uint64)
    cameras = [0x5000000000 + int(i) * 8 for vtable in VTABLES for i in np.flatnonzero(memory == base + vtable)]
    print("cameras:", *(f"{camera:x}" for camera in cameras))

    def read(address, kind):
        data, count = ctypes.create_string_buffer(4), ctypes.c_size_t()
        kernel.ReadProcessMemory(process, address, data, 4, ctypes.byref(count))
        return data.raw[0] if kind == "b" else struct.unpack("<" + kind, data.raw)[0]

    fields = [(0x2290, "f"), (0x2294, "f")]
    for field in filter(None, args.fields.split(",")):
        offset, _, kind = field.partition(":")
        fields.append((int(offset, 16), kind or "f"))
    work = threading.Thread(target=lambda: subprocess.run([sys.executable, str(SEND), str(args.run), *args.steps.split()]))
    work.start()
    start, previous = time.monotonic(), None
    print("time ", *(f"{offset:>8x}" for offset, _ in fields))
    while work.is_alive():
        values = [[read(camera + offset, kind) for offset, kind in fields] for camera in cameras]
        if values != previous:
            previous = values
            text = [" ".join(f"{v:8.4f}" if isinstance(v, float) else f"{v:8}" for v in camera) for camera in values]
            print(f"{time.monotonic() - start:5.2f}", " | ".join(text))
        time.sleep(1 / args.rate)


if __name__ == "__main__":
    main()
