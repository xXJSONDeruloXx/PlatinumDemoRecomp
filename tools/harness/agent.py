"""One command for everything that an agent (or a script) does with a running game, without disturbing anybody.

    python agent.py RUN_DIR start GAME_DIR [--to CHAPTER] [play.py options]   start it in the background
    python agent.py RUN_DIR status              what it is doing now, as JSON
    python agent.py RUN_DIR do STEP...          steps of walk.py and send.py, such as `920,65 space +1 shot=door`
    python agent.py RUN_DIR look [NAME]         take a picture and print where it is
    python agent.py RUN_DIR set KEY=VALUE...    change settings of port.ini while it runs
    python agent.py RUN_DIR fps [SECONDS]       the average frame rate from now on
    python agent.py RUN_DIR wait PATTERN [SECONDS]   until a line of the log matches
    python agent.py RUN_DIR quit

The game has no window, makes no sound, and leaves real controllers alone; `start --window` shows it.
Only the game that belongs to RUN_DIR is ever touched, so another one can run next to it.
Chapters: forest, room, city, citadel. `start` returns once the player can move there. The way to the
room and what follows is long when walked (playthrough.py), so it jumps.
"""
import json
import re
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
CHAPTERS = {"forest": 1, "room": 2, "city": 3, "citadel": 4}


class Run:
    def __init__(self, folder):
        self.folder = Path(folder).resolve()
        self.log = self.folder / "stdout.log"
        self.settings = self.folder / "user/port.ini"

    def pid(self):
        """The process of this run, or None when it has ended."""
        try:
            pid = json.loads((self.folder / "game.json").read_text("utf-8"))["pid"]
        except (OSError, ValueError, KeyError):
            return None
        rows = subprocess.run(["tasklist", "/fi", f"pid eq {pid}", "/fo", "csv", "/nh"],
                              capture_output=True, text=True).stdout
        return pid if "PlatinumDemoRecomp" in rows else None

    def need(self):
        if not self.pid():
            sys.exit("the game of this folder is not running")

    def lines(self, start=0):
        with open(self.log, "rb") as log:
            log.seek(start)
            return log.read().decode("utf-8", "replace").splitlines()

    def do(self, *steps, script="walk.py"):
        done = subprocess.run([sys.executable, str(HERE / script), str(self.folder), *steps],
                              capture_output=True, text=True)
        return (done.stdout + done.stderr).strip()

    def wait(self, pattern, seconds, meanwhile=None):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.need()
            if self.log.exists():
                for line in self.lines():
                    if re.search(pattern, line):
                        return line
            if meanwhile:
                meanwhile()
            time.sleep(1)
        return None


def read_settings(run):
    return dict(re.findall(r"^(\w+) *= *(.*?) *$", run.settings.read_text("utf-8"), re.MULTILINE))


def start(run, arguments):
    if run.pid():
        sys.exit("the game of this folder is running already")
    goal = "forest"
    if "--to" in arguments:
        place = arguments.index("--to")
        goal = arguments[place + 1]
        del arguments[place:place + 2]
    if goal not in CHAPTERS:
        sys.exit(f"no such chapter: {goal}")
    game, *options = arguments
    run.folder.mkdir(parents=True, exist_ok=True)
    (run.folder / "game.json").unlink(missing_ok=True)
    run.log.unlink(missing_ok=True)
    with open(run.folder / "agent.log", "w", encoding="utf-8") as log:
        subprocess.Popen([sys.executable, str(HERE / "play.py"), str(run.folder), game, "--live", "--seconds", "7200",
                          "--every", "100000", "--port", "skip_intros=2", *options],
                         stdin=subprocess.DEVNULL, stdout=log, stderr=log,
                         creationflags=subprocess.CREATE_NO_WINDOW | subprocess.CREATE_NEW_PROCESS_GROUP)
    end = time.monotonic() + 30
    while not run.pid():
        if time.monotonic() > end:
            sys.exit(f"the game did not start, see {run.folder / 'agent.log'}")
        time.sleep(0.5)
    if not run.wait("opening scene", 120, lambda: run.do("enter", "+1", script="send.py")):
        sys.exit("the game did not get to the opening scene")
    if not run.wait("Chapter 1 has started", 90):
        sys.exit("the forest did not begin")
    time.sleep(8)
    if goal != "forest":
        run.do(f"chapter={goal}", script="send.py")
        if not run.wait(f"Chapter {CHAPTERS[goal]} has started", 90):
            sys.exit(f"{goal} did not begin")
        time.sleep(14)
    status(run)


def status(run):
    pid = run.pid()
    answer = {"running": bool(pid)}
    if run.log.exists():
        lines = run.lines()
        rates = [found[1] for line in lines if (found := re.search(r"Frame rate: ([\d.]+)", line))]
        chapters = [found[1] for line in lines if (found := re.search(r"Chapter (\d) has started", line))]
        names = {str(number): name for name, number in CHAPTERS.items()}
        answer["fps"] = float(rates[-1]) if rates else None
        answer["chapter"] = names.get(chapters[-1]) if chapters else None
        answer["critical"] = [line for line in lines if "<Critical>" in line or "Unhandled" in line][-3:]
    if pid:
        answer["pid"] = pid
        place = re.search(r"at (\S+) height (\S+) facing (\S+)", run.do("where"))
        answer["place"] = dict(zip(("at", "height", "facing"), place.groups())) if place else None
    if run.settings.exists():
        answer["settings"] = read_settings(run)
    print(json.dumps(answer, indent=1))


def change(run, pairs):
    """Writes the file as the menu does, and has the game read it again."""
    text = run.settings.read_text("utf-8")
    wanted = dict(pair.split("=", 1) for pair in pairs)
    for key, value in wanted.items():
        text, count = re.subn(rf"^({re.escape(key)} *= *).*$", lambda found: found[1] + value, text,
                              flags=re.MULTILINE)
        if not count:
            text += f"{key} = {value}\n"
    run.settings.write_text(text, "utf-8")
    run.do("reload", "+1", script="send.py")
    now = read_settings(run)  # The game has written what it made of them.
    print(" ".join(f"{key}={now.get(key, '(no such setting)')}" for key in wanted))


def frame_rate(run, seconds):
    begin = run.log.stat().st_size
    time.sleep(seconds)
    rates = [float(found[1]) for line in run.lines(begin) if (found := re.search(r"Frame rate: ([\d.]+)", line))]
    if rates:
        print(f"{sum(rates) / len(rates):.1f} FPS, from {min(rates)} to {max(rates)}")
    else:
        print("no frame rate in the log")


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    run, what, arguments = Run(sys.argv[1]), sys.argv[2], sys.argv[3:]
    if what == "start":
        return start(run, arguments)
    if what == "status":
        return status(run)
    run.need()
    if what == "do":
        print(run.do(*arguments))
    elif what == "look":
        name = arguments[0] if arguments else "look"
        run.do(f"shot={name}", script="send.py")
        print(run.folder / f"{name}.png")
    elif what == "set":
        change(run, arguments)
    elif what == "fps":
        frame_rate(run, float(arguments[0]) if arguments else 10)
    elif what == "wait":
        line = run.wait(arguments[0], float(arguments[1]) if len(arguments) > 1 else 60)
        print(line or "it did not come")
        return 0 if line else 1
    elif what == "quit":
        run.do("quit", script="send.py")
        end = time.monotonic() + 20
        while run.pid() and time.monotonic() < end:
            time.sleep(0.5)
        print("still running" if run.pid() else "ended")
    else:
        sys.exit(f"no such command: {what}")


if __name__ == "__main__":
    sys.exit(main())
