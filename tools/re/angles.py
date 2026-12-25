"""Find values in the running game that follow a turn of the camera.

    python angles.py RUN_DIR PID [--start 0x5000000000] [--size 0x42000000] [--keys l,j]

The game has to stand still in the open. The script takes snapshots of the guest memory while it
turns the camera with two opposite keys, and prints the floats that stay put while nothing is
pressed, and move one way for the first key and the other way for the second.
"""
import argparse
import ctypes
import subprocess
import sys
import time
from ctypes import wintypes
from pathlib import Path

import numpy as np

SEND = Path(__file__).resolve().parents[1] / "harness/send.py"
kernel = ctypes.WinDLL("kernel32", use_last_error=True)
kernel.OpenProcess.restype = wintypes.HANDLE
kernel.ReadProcessMemory.argtypes = [wintypes.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                     ctypes.POINTER(ctypes.c_size_t)]
CHUNK = 1 << 20


def snapshot(process, start, size):
    data = np.zeros(size // 4, np.float32)
    count = ctypes.c_size_t()
    for offset in range(0, size, CHUNK):
        kernel.ReadProcessMemory(process, start + offset, data.ctypes.data + offset, CHUNK, ctypes.byref(count))
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("run", type=Path)
    parser.add_argument("pid", type=int)
    parser.add_argument("--start", type=lambda text: int(text, 0), default=0x5000000000)
    parser.add_argument("--size", type=lambda text: int(text, 0), default=0x42000000)
    parser.add_argument("--keys", default="l,j")
    parser.add_argument("--most", type=int, default=80)
    args = parser.parse_args()
    process = kernel.OpenProcess(0x0410, False, args.pid)
    if not process:
        sys.exit("cannot open the process")

    def turn(key):
        subprocess.run([sys.executable, str(SEND), str(args.run), key + "*0.3", "+1.5"], check=True,
                       stdout=subprocess.DEVNULL)

    first, second = args.keys.split(",")
    with np.errstate(all="ignore"):
        before = snapshot(process, args.start, args.size)
        time.sleep(0.5)
        still = np.abs(snapshot(process, args.start, args.size) - before) < 1e-5
        still &= np.abs(before) < 400
        index = np.flatnonzero(still)
        values = [before[index]]
        for key in (first, first, second, second):
            turn(key)
            values.append(snapshot(process, args.start, args.size)[index])
        steps = [b - a for a, b in zip(values, values[1:])]
        sign = np.sign(steps[0])
        good = (np.sign(steps[1]) == sign) & (np.sign(steps[2]) == -sign) & (np.sign(steps[3]) == -sign)
        good &= np.min(np.abs(steps), axis=0) > 1e-2
        # The four turns are of the same length.
        size = np.abs(steps)
        good &= (size.max(axis=0) - size.min(axis=0)) < 0.35 * size.max(axis=0)
    found = np.flatnonzero(good)
    print(len(found), "values")
    for i in found[:args.most]:
        print(f"{args.start + int(index[i]) * 4:x}", " ".join(f"{v[i]:.4f}" for v in values))


if __name__ == "__main__":
    main()
