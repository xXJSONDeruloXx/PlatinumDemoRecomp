"""Play the whole demo without anybody at the keyboard, and take pictures on the way.

    python playthrough.py RUN_DIR GAME_DIR [--from STAGE] [--to STAGE] [play.py options]

Stages: forest, room, table, city, citadel, boss, end, title.
It starts the game with play.py, walks from place to place with walk.py, and fights. Every stage prints
a line and leaves RUN_DIR/stage-NAME.png. After the stage given with --to the game keeps running for
send.py and walk.py; `send.py RUN_DIR quit` ends it. This takes about 20 minutes to the end.
"""
import argparse
import math
import re
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
STAGES = ["forest", "room", "table", "city", "citadel", "boss", "end", "title"]
# The warning, the logo, the language and brightness, the first words, skipping the film.
START_KEYS = "44:enter,52:enter,140:enter,145:space,150:enter"

FOREST = """-118,5.5 -122.8,4.7 -127.2,8.3 -132.7,11 -136.2,13.4 -139.5,19.8 -142,27.3 +3 -143.8,39.9 -145.5,41.5 +9
-147.1,43.6 -152,44.8 -157,44.8 -163,45 -169.9,44.2 -177,45 -181.3,51.2 -187.6,56.7 -189.4,65 -188.6,69.5 -183.4,74
-180.7,78.7 -178,86 +24"""
FIRST_EQUIPMENT = """enter +1 enter +1.5 tab +1.5 enter +0.8 enter +0.8 right +0.6 enter +0.8 down +0.5 enter +0.8
backspace +1.2"""
TO_BOWL = """-178,90 -181,105 -190,113 -200,121 -215,135 -214.9,134.4 face=174 w*4 space +2 -218,141 -216.4,144.3 +1
space +7"""
SECOND_EQUIPMENT = """enter +14 enter +2 tab +1.5 left +0.4 enter +0.8 down +0.4 down +0.4 enter +0.8 backspace +1.3 4
+0.8"""
TO_CHAIR = "920,65 960,58 972,47"
TO_TABLE = """984,37 979,29 990,22 1000,22 1006,28 1008,42 1006,52 1003,58 996,66 990.6,68.1^-27.2
989.6,64.1^-25.8 989.2,62.1^-24.9 988.6,59.4^-23.2 987.9,57.6^-21.9 985.4,56.7^-21 984.3,56.6^-21
face=41 space w*0.9 +0.4 982.3,54.7^-19.4 981.2,51.4^-18.6 980.7,46.8^-18.3 980.7,44.5^-17.4 983.7,44.9^-17.4 987.9,44.8^-17 991,45.3^-16.4 994.1,45.8^-15.7
998.2,46.8^-15.2 1000,47.1^-14.4 1001.2,47.5^-13.5 1002.5,47.7^-12.6 1005.2,47.4^-12 1008.3,41.9^-11.9"""
OUT_OF_GAP = " ".join(f"face={angle} space +0.2 w*1.2 +0.5" for angle in (120, 150, 180))
ON_BOOKS = "985.4,56.7^-21"  # The step of TO_TABLE that the gap lies behind.
AROUND_GAP = "980,60 983,58.3"
TO_CITY = "1030,24 1044,28 1050,34 1053,33.5 1062,33.5"
TO_SQUARE = """3437,-686 3436,-700 3434.5,-707 3439,-709 3441.4,-701.4 3446.8,-693.7 3448,-686 3454,-686.4 3458.2,-689.6
3462.2,-692.7 3469.3,-693.2 3472,-698 3467,-708.4"""
TO_CITADEL = """3470,-700 3479,-700 3493,-703.5 3498,-711 3504.5,-720 3511.5,-730 3518.6,-740 3534,-763 3547,-782
3553,-789"""
ROUND = "mmb f +0.8 lmb*7 +7 rmb*1.5 +1.5"
ENDING_PLATE = (112.05, -252)
AROUND_STATUE = "62,-236 75,-228 86,-233"  # It falls in the fight, and lies in the way to the plate.


class Playthrough:
    def __init__(self, run, game):
        self.run, self.game, self.begun = run, game, time.monotonic()
        self.log, self.log_end = run / "stdout.log", 0

    def say(self, text):
        print(f"{time.monotonic() - self.begun:6.0f} s  {text}", flush=True)

    def steps(self, text):
        """Runs steps of walk.py and returns what it said."""
        if self.game and self.game.poll() is not None:
            sys.exit("the game has ended")
        done = subprocess.run([sys.executable, str(HERE / "walk.py"), str(self.run), *text.split()],
                              capture_output=True, text=True)
        return done.stdout + done.stderr

    def go(self, text):
        for line in self.steps(text).splitlines():
            if "STUCK" in line or "rror" in line:
                self.say(line)

    def place(self):
        found = re.search(r"at (-?[0-9.]+),(-?[0-9.]+) height", self.steps("where"))
        return (float(found[1]), float(found[2])) if found else None

    def let_go(self):
        """Ends a lock on an enemy: the camera follows it then, and nobody can walk by camera."""
        for angle in (0, 120, -120, 60):
            facing = re.search(r"facing (-?[0-9]+)", self.steps(f"face={angle}"))
            if facing and abs((int(facing[1]) - angle + 180) % 360 - 180) < 15:
                if angle:
                    return
            else:
                self.steps("mmb +0.7")

    def wait_for(self, is_there, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            place = self.place()
            if place and is_there(*place):
                return True
            time.sleep(3)
        return False

    def wait_for_log(self, words, seconds):
        """Waits until the log has the words, after what was found in it before."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            with open(self.log, "rb") as file:
                file.seek(self.log_end)
                found = file.read().find(words)
            if found >= 0:
                self.log_end += found + len(words)
                return True
            time.sleep(2)
        return False

    def arrived(self, stage):
        self.steps(f"shot=stage-{stage}")
        self.say(f"{stage}: {self.place()}")

    def forest(self):
        time.sleep(155)
        for _ in range(60):
            said = self.steps("-110.7,6.7")
            if "STUCK" not in said and "rror" not in said and "at " in said:
                return True
            time.sleep(4)
        return False

    def room(self):
        self.go(FOREST)
        self.go(FIRST_EQUIPMENT)
        for _ in range(6):
            self.go("mmb lmb*9 +9.5 mmb lmb*9 +9.5")
            self.let_go()
            self.go(TO_BOWL)
            if self.wait_for(lambda x, _: x > 500, 30):
                time.sleep(12)
                self.go(SECOND_EQUIPMENT)
                return True
        return False

    def table(self):
        if self.place()[0] < 980:
            self.go(TO_CHAIR)
        way = TO_TABLE
        for _ in range(8):  # A missed jump ends on the floor, or in a gap between the books and boxes.
            self.let_go()
            self.go(way)
            x, z = self.place()
            if abs(x - 1008) < 3 and abs(z - 42) < 3:
                return True
            self.steps(OUT_OF_GAP)
            height = re.search(r"height (-?[0-9.]+)", self.steps("where"))
            is_on_books = height and -22 < float(height[1]) < -20 and x < 990
            way = f"{AROUND_GAP} {TO_TABLE[TO_TABLE.index(ON_BOOKS):]}" if is_on_books else TO_TABLE
        return False

    def city(self):
        """The ring opens when the creatures on the table are beaten."""
        for _ in range(4):
            self.go("mmb lmb*6 +7 mmb lmb*6 +7 mmb lmb*6 +7")
            self.let_go()
            if "height -11" not in self.steps("where") and not self.table():
                return False
            self.go(TO_CITY)
            if self.wait_for(lambda x, _: x > 3000, 25):
                return True
            self.go("1035,24 1012,24 1006,28")
            if not self.table():
                return False
        return False

    def citadel(self):
        time.sleep(8)
        self.go(TO_SQUARE)
        self.steps("+6 shot=stage-night")
        self.go(TO_CITADEL)
        return self.wait_for(lambda x, _: x < 200, 90)

    def boss(self):
        time.sleep(8)
        self.steps("36,-252")
        time.sleep(48)
        self.steps("+1 shot=stage-fight")
        return True

    def on_plate(self):
        place = self.place()
        return place is not None and math.dist(place, ENDING_PLATE) < 2.5

    def end(self):
        """The last plate works once the giant is beaten. Nobody can walk any more in the film after it."""
        for number in range(1, 41):
            self.go(" ".join([ROUND] * 6))
            self.go("q*1.5,r*1.5 +1.5 lmb*6 +6")
            self.steps(f"shot=fight-{number:02}")
            if number % 2:
                continue
            self.let_go()
            to_plate = f"{ENDING_PLATE[0]},{ENDING_PLATE[1]}"
            self.go(to_plate)
            if not self.on_plate():
                self.go(f"{AROUND_STATUE} {to_plate}")
            self.steps("+2 shot=stage-plate")
            place = self.place()
            self.say(f"round {number}: {place}")
            if not self.on_plate():
                continue
            self.log_end = self.log.stat().st_size
            self.steps("space +3 space +12")  # The plate asks first, and "Yes" is chosen.
            place = self.place()
            self.steps("w*1.5 +2")
            if self.place() == place:
                return True
        return False

    def title(self):
        """Names the guide, orders the game in a store that is closed, and is back at the title."""
        if not self.wait_for_log(b"sceImeDialogInit: successful", 240):
            return False
        self.steps("+3 shot=stage-name text=Kweh +1 enter +3 space +5 space +5 space +5 space +5 space +16")
        self.steps("shot=stage-order space +6 shot=stage-ordered space")
        there = self.wait_for_log(b"/app0/menu/title/title_epd/", 120)
        time.sleep(15)
        return there


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("run", type=Path)
    parser.add_argument("game", type=Path)
    parser.add_argument("--to", choices=STAGES, default="end")
    parser.add_argument("--from", choices=STAGES, dest="first", help="go on in a game that is already running")
    args, options = parser.parse_known_args()
    game = None if args.first else subprocess.Popen(
        [sys.executable, str(HERE / "play.py"), str(args.run), str(args.game), "--live", "--seconds", "7200",
         "--every", "100000", "--keys", START_KEYS, *options])
    play = Playthrough(args.run.resolve(), game)
    for stage in STAGES[STAGES.index(args.first or STAGES[0]):STAGES.index(args.to) + 1]:
        if not getattr(play, stage)():
            play.steps(f"shot=stage-{stage}")
            play.say(f"{stage}: did not get there. The game keeps running")
            break
        play.arrived(stage)
    else:
        play.say("DONE")
    return game.wait() if game else 0


if __name__ == "__main__":
    sys.exit(main())
