"""Steer a game started with `play.py --live`.

    python send.py RUN_DIR STEP...

Steps run in order: a key or mouse button (`n`, `lmb`), a part of a controller (`pad.xbox` plugs one in,
then `pad.a` or `pad.lx+*2`), a held key (`w*3`), a motion of the mouse in
pixels, all at once or spread over some seconds (`mouse=300,0`, `mouse=300,0*2`), a pause in seconds (`+2.5`), typed text
(`text=Noctis`), the place of the pointer (`point=640,360`), a later chapter (`chapter=city`), a capture
(`shot` or `shot=NAME`), `reload` (reads port.ini again) or `quit`. A held key does not block, so `w*3 +1 e` presses e while walking.
All captures of one call are put together in RUN_DIR/last.png.
"""
import sys
import time
from pathlib import Path

from PIL import Image


def main():
    run, shots = Path(sys.argv[1]), []
    for number, step in enumerate(sys.argv[2:]):
        if step.startswith("+"):
            time.sleep(float(step[1:]))
            continue
        if step.startswith("mouse="):
            motion, _, duration = step[6:].partition("*")
            goal, parts = [int(part) for part in motion.split(",")], max(1, int(float(duration or 0) * 60))
            for part in range(parts):
                x, y = (total * (part + 1) // parts - total * part // parts for total in goal)
                with open(run / "commands", "a", encoding="utf-8", newline="") as commands:
                    commands.write(f"mouse {x} {y}" + chr(10))
                time.sleep(float(duration or 0) / parts)
            continue
        if step.startswith(("text=", "point=", "chapter=")):
            kind, _, value = step.partition("=")
            step = f"{kind} {value if kind == 'text' else value.replace(',', ' ')}"
        if step.startswith("shot"):
            name = step.partition("=")[2] or f"live{number}"
            file = run / f"{name}.png"
            file.unlink(missing_ok=True)
            step = f"shot {name}"
            shots.append(file)
        with open(run / "commands", "a", encoding="utf-8", newline="") as commands:
            commands.write(step + "\n")
        if step.startswith("shot"):
            deadline = time.monotonic() + 10
            while not file.exists():
                if time.monotonic() > deadline:
                    sys.exit("the game took no capture: is it still running?")
                time.sleep(0.05)
    if shots:
        images = [Image.open(shot) for shot in shots]
        columns = 1 if len(images) == 1 else 2 if len(images) <= 4 else 3
        width = 1600 // columns
        height = width * images[0].height // images[0].width
        rows = -(-len(images) // columns)
        sheet = Image.new("RGB", (width * columns, height * rows))
        for i, image in enumerate(images):
            sheet.paste(image.resize((width, height), Image.LANCZOS), (i % columns * width, i // columns * height))
        sheet.save(run / "last.png")
        print(run / "last.png")


if __name__ == "__main__":
    main()
