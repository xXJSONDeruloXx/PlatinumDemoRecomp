"""Run the port in a profile of its own, so that several set-ups can be tested side by side.

    python play.py RUN_DIR GAME_DIR [--set GPU.direct_memory_access_enabled=true] [--port fps_limit=120]
                   [--seconds 100] [--every 5] [--keys "20:n"] [--exe build/PlatinumDemoRecomp.exe]
                   [--window]

The game runs without a window, sound or real controllers, so that it disturbs nobody. --window shows it.

RUN_DIR/user is the profile; --set edits its config.json and --port its port.ini. Shader caches and
saves stay in it between runs. Everything else goes to drive.py, which writes captures and report.json.
"""
import argparse
import json
import re
import shutil
import subprocess
import sys
from collections import Counter
from pathlib import Path

HERE = Path(__file__).resolve().parent


def value(text):
    try:
        return json.loads(text)
    except ValueError:
        return text


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("run", type=Path)
    parser.add_argument("game", type=Path)
    parser.add_argument("--set", action="append", default=[])
    parser.add_argument("--port", action="append", default=[])
    parser.add_argument("--exe", type=Path, default=HERE.parents[1] / "build/PlatinumDemoRecomp.exe")
    parser.add_argument("--seconds", default="100")
    parser.add_argument("--every", default="5")
    parser.add_argument("--keys", default="")
    parser.add_argument("--live", action="store_true")
    parser.add_argument("--window", action="store_true", help="show the game")
    args = parser.parse_args()

    run = args.run.resolve()
    user = run / "user"
    user.mkdir(parents=True, exist_ok=True)
    for old in run.glob("*.png"):
        old.unlink()

    config_file = user / "config.json"
    config = json.loads(config_file.read_text("utf-8")) if config_file.exists() else {}
    for entry in ["Log.sync=true", "General.show_splash=false", *args.set]:
        path, _, text = entry.partition("=")
        group, _, name = path.partition(".")
        config.setdefault(group, {})[name] = value(text)
    config_file.write_text(json.dumps(config, indent=2), "utf-8")
    args.port.insert(0, "fullscreen=false")  # A later one wins.
    if args.port:
        (user / "port.ini").write_text("\n".join(args.port) + "\n", "utf-8")

    exe = run / args.exe.name  # A copy, so that the port can be rebuilt while it runs.
    shutil.copy2(args.exe, exe)
    for library in [*args.exe.parent.glob("*.dll"), *args.exe.parent.glob("pipelines.bin")]:
        shutil.copy2(library, run / library.name)
    code = subprocess.call([sys.executable, str(HERE / "drive.py"), "--out", str(run), "--cwd", str(run),
                            "--seconds", args.seconds, "--every", args.every, "--keys", args.keys, *["--live"] * args.live, "--",
                            str(exe), "-g", str(args.game.resolve() / "eboot.bin"),
                            *["--headless"] * (not args.window)],
                           stdout=subprocess.DEVNULL)

    report = json.loads((run / "report.json").read_text("utf-8"))
    log = (run / "stdout.log").read_text("utf-8", "replace")
    problems = Counter(re.sub(r"0x[0-9a-f]+|\d{3,}", "#", line.split("> ", 1)[-1])[:170]
                       for line in log.splitlines() if "<Error>" in line or "<Critical>" in line)
    rates = re.findall(r"Frame rate: ([\d.]+)", log)
    print(f"{run.name}: ran {report['ran_seconds']} s, exit code {report['exit_code']}")
    print("frame rates:", " ".join(rates))
    for text, count in problems.most_common(12):
        print(f"{count:6} {text}")
    return code


if __name__ == "__main__":
    sys.exit(main())
