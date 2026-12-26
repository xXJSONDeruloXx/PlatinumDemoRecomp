"""Walk to places in a game started with `play.py --live`, with the keyboard and the mouse camera.

    python walk.py RUN_DIR STEP...

Steps run in order: a place (`-110.7,6.7`, metres on the two level axes), a place to climb to
(`-110.7,6.7^3.2`, with its height; the steps end where that fails), a direction and a distance
(`by=90,15`, degrees and metres, where 0 is where the camera looks now), a direction to look in
(`look=-60` relative to now, `face=180` absolute), `where`, or anything send.py knows. The script says
where it ended, or where it got stuck. It needs mouse sensitivity 1.
"""
import ctypes
import math
import re
import struct
import subprocess
import sys
import time
from pathlib import Path

import numpy as np

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "re"))
from angles import kernel, snapshot  # noqa: E402

CAMERA_VTABLE = 0x30438E0
RADIANS_PER_PIXEL = 0.0008
PITCH = -0.1  # Slightly down.


def turn_between(a, b):
    return (b - a + math.pi) % math.tau - math.pi


class Game:
    def __init__(self, run):
        self.run = run
        rows = subprocess.run(["tasklist", "/fo", "csv", "/nh"], capture_output=True, text=True).stdout
        found = re.search(r'"(?:PlatinumDemoRecomp|shadps4).exe","([0-9]+)"', rows)
        self.process = kernel.OpenProcess(0x0410, False, int(found[1]))
        log = (run / "stdout.log").read_bytes()
        self.vtable = int(re.search(rb"Loading module eboot.bin to 0x([0-9a-f]+)", log)[1], 16) + CAMERA_VTABLE
        self.camera = 0

    def read(self, address, layout):
        data = ctypes.create_string_buffer(struct.calcsize(layout))
        kernel.ReadProcessMemory(self.process, address, data, len(data), ctypes.byref(ctypes.c_size_t()))
        return struct.unpack(layout, data.raw)

    def state(self):
        """Yaw, pitch and the place of the player."""
        if not self.camera or self.read(self.camera, "<Q")[0] != self.vtable:
            memory = snapshot(self.process, 0x5000000000, 0x42000000).view(np.uint64)
            found = np.flatnonzero(memory == self.vtable)
            if not len(found):
                sys.exit("there is no player to steer")
            self.camera = 0x5000000000 + int(found[-1]) * 8
        return *self.read(self.camera + 0x2290, "<2f"), *self.read(self.camera + 0x29E0, "<3f")

    def command(self, text):
        with open(self.run / "commands", "a", encoding="utf-8", newline="") as commands:
            commands.write(text + "\n")

    def face(self, yaw, most=0.25):
        now, pitch, *_ = self.state()
        turn, tilt = turn_between(now, yaw), PITCH - pitch
        x, y = (round(-max(-most, min(most, part)) / RADIANS_PER_PIXEL) for part in (turn, tilt))
        self.command(f"mouse {x} {y}")
        return abs(turn)

    def walk(self, x, z, near=1.2):
        history, jumps, begun = [], 0, time.monotonic()
        while True:
            _, _, px, _, pz = self.state()
            if math.hypot(x - px, z - pz) < near:
                return True
            now = time.monotonic()
            history.append((now, px, pz))
            if self.face(math.atan2(px - x, pz - z)) < 0.6:
                self.command("hold w 0.35")
            old = next(entry for entry in history if entry[0] >= now - 1.5)
            if now - history[0][0] > 1.5 and math.hypot(px - old[1], pz - old[2]) < 0.4:
                if jumps == 3:
                    return False
                jumps += 1
                history.clear()
                self.command("space")
            if now - begun > 90:
                return False
            time.sleep(0.1)

    def climb(self, x, z, height):
        """Walk or jump to a place close by, and see that the player stands on it."""
        begun = moved = jumped = time.monotonic()
        last = (0, 0)
        while time.monotonic() - begun < 12:
            _, _, px, py, pz = self.state()
            now = time.monotonic()
            distance = math.hypot(x - px, z - pz)
            if distance < 0.7 and abs(py - height) < 0.6:
                time.sleep(0.4)
                if abs(self.state()[3] - height) < 0.9:
                    return True
            if math.dist(last, (px, pz)) > 0.1:
                last, moved = (px, pz), now
            if self.face(math.atan2(px - x, pz - z)) < 0.3 and distance > 0.3:
                self.command("hold w 0.15")
                blocked = now - moved > 0.4
                if now - jumped > 1.3 and (blocked or height - py > 0.5 and distance < 2.2):
                    self.command("space")
                    jumped = now
            time.sleep(0.05)
        return False


def main():
    game = Game(Path(sys.argv[1]))
    others = []

    def send():
        if others:
            subprocess.run([sys.executable, str(HERE / "send.py"), sys.argv[1], *others], check=True)
            others.clear()

    for step in sys.argv[2:]:
        name, _, value = step.partition("=")
        place = re.fullmatch(r"(-?[\d.]+),(-?[\d.]+)(?:\^(-?[\d.]+))?", step)
        if not (place or name in ("by", "look", "face", "where")):
            others.append(step)
            continue
        send()
        yaw, _, x, _, z = game.state()
        good = True
        if place and place[3]:
            good = game.climb(*map(float, place.groups()))
        elif place:
            good = game.walk(float(place[1]), float(place[2]))
        elif name == "by":
            angle, distance = map(float, value.split(","))
            yaw -= math.radians(angle)
            good = game.walk(x - math.sin(yaw) * distance, z - math.cos(yaw) * distance)
        elif name in ("look", "face"):
            goal = math.radians(float(value)) if name == "face" else yaw - math.radians(float(value))
            for _ in range(60):
                if game.face(goal, 0.15) < 0.02:
                    break
                time.sleep(0.05)
        yaw, _, x, y, z = game.state()
        print(f"{step}: {'at' if good else 'STUCK at'} {x:.1f},{z:.1f} height {y:.1f} facing {math.degrees(yaw):.0f}")
        if place and place[3] and not good:
            return
    send()


if __name__ == "__main__":
    main()
