"""Launch a build, feed it scripted input, capture its window and report what happened.

    python drive.py --out DIR [--seconds 50] [--every 5] [--keys "12:enter,15:w*3"] -- game.exe args...

--keys holds comma separated `second:key` or `second:key*hold_seconds` entries.
With --live the game also obeys lines appended to DIR/commands while it runs (see send.py):
`KEY[*HOLD][,KEY[*HOLD]...]`, `shot NAME` and `quit`.
Input goes to the game's own window, so it needs neither focus nor the foreground. A game that was
started with `--headless` never shows that window, and takes the pictures itself.
Only the process started here is ever stopped. The result is printed and saved as DIR/report.json.
"""
import argparse
import ctypes
import json
import subprocess
import sys
import time
from ctypes import wintypes
from pathlib import Path

from PIL import Image, ImageChops, ImageStat

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))

HANDLES = {
    user32: ("GetDC", "GetWindowDC"),
    gdi32: ("CreateCompatibleDC", "CreateCompatibleBitmap", "SelectObject"),
}
for lib, names in HANDLES.items():
    for name in names:
        getattr(lib, name).restype = ctypes.c_void_p
gdi32.CreateCompatibleDC.argtypes = [ctypes.c_void_p]
gdi32.CreateCompatibleBitmap.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
gdi32.SelectObject.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
gdi32.DeleteObject.argtypes = [ctypes.c_void_p]
gdi32.DeleteDC.argtypes = [ctypes.c_void_p]
gdi32.GetDIBits.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT, wintypes.UINT,
                            ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]
user32.GetDC.argtypes = [wintypes.HWND]
user32.ReleaseDC.argtypes = [wintypes.HWND, ctypes.c_void_p]
user32.PrintWindow.argtypes = [wintypes.HWND, ctypes.c_void_p, wintypes.UINT]
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]

PW_CLIENTONLY_FULLCONTENT = 3
WM_KEYDOWN, WM_KEYUP = 0x100, 0x101
# Messages of the port, see runtime/src/port/test_input.cpp.
WM_MOTION, WM_BUTTON, WM_PAD, WM_TEXT, WM_POINTER, WM_CHAPTER, WM_CAPTURE, WM_SETTINGS = (
    0x8000 + number for number in range(77, 85))
CHAPTERS = {"forest": 1, "room": 2, "city": 3, "citadel": 4}
PADS = {"xbox": 0x045E0B12, "ps5": 0x054C0CE6, "ps4": 0x054C09CC, "none": 0}
PAD_BUTTONS = {name: 0x100 + i for i, name in enumerate(
    ("a", "b", "x", "y", "view", "guide", "menu", "ls", "rs", "lb", "rb", "up", "down", "left", "right"))}
PAD_AXES = {name: 0x200 + i for i, name in enumerate(("lx", "ly", "rx", "ry", "lt", "rt"))}
BUTTONS = {"lmb": 1, "mmb": 2, "rmb": 3}
VK = {"enter": 0x0D, "esc": 0x1B, "space": 0x20, "tab": 0x09, "backspace": 0x08, "shift": 0x10, "lshift": 0x10, "lctrl": 0x11,
      "left": 0x25, "up": 0x26, "right": 0x27, "down": 0x28, "insert": 0x2D, "f1": 0x70, "f9": 0x78, "f10": 0x79, "f12": 0x7B}
EXTENDED = {"left", "up", "right", "down", "insert"}


class BitmapInfo(ctypes.Structure):
    _fields_ = [("size", wintypes.DWORD), ("width", wintypes.LONG), ("height", wintypes.LONG),
                ("planes", wintypes.WORD), ("bits", wintypes.WORD), ("compression", wintypes.DWORD),
                ("image_size", wintypes.DWORD), ("xppm", wintypes.LONG), ("yppm", wintypes.LONG),
                ("used", wintypes.DWORD), ("important", wintypes.DWORD), ("colors", wintypes.DWORD * 3)]


def find_window(pid, headless=False):
    """The largest window of the game. In a headless one that is hidden."""
    best = [None, 0]

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def visit(hwnd, _):
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        if owner.value == pid and (headless or user32.IsWindowVisible(hwnd)):
            name = ctypes.create_unicode_buffer(64)
            user32.GetClassNameW(hwnd, name, 64)
            rect = wintypes.RECT()
            user32.GetClientRect(hwnd, ctypes.byref(rect))
            is_game = name.value == "SDL_app" if headless else name.value != "ConsoleWindowClass"
            if is_game and rect.right * rect.bottom > best[1]:
                best[:] = [hwnd, rect.right * rect.bottom]
        return True

    user32.EnumWindows(visit, 0)
    return best[0]


def title(hwnd):
    text = ctypes.create_unicode_buffer(256)
    user32.GetWindowTextW(hwnd, text, 256)
    return text.value


def capture(hwnd):
    rect = wintypes.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(rect))
    w, h = rect.right, rect.bottom
    if not w or not h:
        return None
    screen = user32.GetDC(None)
    dc = gdi32.CreateCompatibleDC(screen)
    bmp = gdi32.CreateCompatibleBitmap(screen, w, h)
    old = gdi32.SelectObject(dc, bmp)
    ok = user32.PrintWindow(hwnd, dc, PW_CLIENTONLY_FULLCONTENT)
    gdi32.SelectObject(dc, old)
    info = BitmapInfo(size=40, width=w, height=-h, planes=1, bits=32)
    data = ctypes.create_string_buffer(w * h * 4)
    gdi32.GetDIBits(dc, bmp, 0, h, data, ctypes.byref(info), 0)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(dc)
    user32.ReleaseDC(None, screen)
    return Image.frombuffer("RGB", (w, h), data, "raw", "BGRX", 0, 1).copy() if ok else None


class Camera:
    """Takes pictures of the game, and hands them on when they are there."""

    def __init__(self, folder):
        self.folder, self.waiting = folder, []
        self.old = set(folder.glob("*.png")) if folder else set()

    def take(self, hwnd, use):
        if not self.folder:
            image = capture(hwnd)
            if image:
                use(image)
            return
        user32.PostMessageW(hwnd, WM_CAPTURE, 0, 0)
        self.waiting.append(use)

    def look(self):
        """The game saves its pictures in the order they were asked for."""
        if not self.waiting:
            return
        for file in sorted(set(self.folder.glob("*.png")) - self.old):
            try:
                with Image.open(file) as picture:
                    image = picture.convert("RGB")
                file.unlink()
            except OSError:
                return  # It is still being written.
            if self.waiting:
                self.waiting.pop(0)(image)


def send_motion(hwnd, x, y):
    user32.PostMessageW(hwnd, WM_MOTION, x & 0xFFFFFFFF, y)


def send_text(hwnd, text):
    """Types: every character comes as a key and as text, as from a keyboard."""
    for character in text:
        is_key = character.isascii() and (character.isalnum() or character == " ")
        if is_key:
            send_key(hwnd, character, True)
        user32.PostMessageW(hwnd, WM_TEXT, ord(character), 0)
        if is_key:
            send_key(hwnd, character, False)
        time.sleep(0.05)


def send_pad(hwnd, name, down):
    """`pad.a` is a button, `pad.lx+` or `pad.rt+` pushes a stick or trigger, `pad.xbox` plugs one in."""
    if name in PADS:
        if down:
            user32.PostMessageW(hwnd, WM_PAD, 0x300, PADS[name])
    elif name in PAD_BUTTONS:
        user32.PostMessageW(hwnd, WM_PAD, PAD_BUTTONS[name], int(down))
    elif name[:-1] in PAD_AXES:
        user32.PostMessageW(hwnd, WM_PAD, PAD_AXES[name[:-1]], (32767 if name[-1] == "+" else -32768) * down)
    else:
        print("no such part of a controller:", name)


def send_key(hwnd, name, down):
    name = name.lower()
    if name.startswith("pad."):
        send_pad(hwnd, name[4:], down)
        return
    if name in BUTTONS:
        user32.PostMessageW(hwnd, WM_BUTTON, BUTTONS[name], int(down))
        return
    vk = VK.get(name) or (ord(name.upper()) if len(name) == 1 else 0)
    if not vk:
        print("no such key:", name)
        return
    lparam = 1 | (user32.MapVirtualKeyW(vk, 0) << 16) | ((name in EXTENDED) << 24)
    user32.PostMessageW(hwnd, WM_KEYDOWN if down else WM_KEYUP, vk, lparam if down else lparam | 0xC0000000)


def end_with_us(game):
    """Puts the game in a job that Windows ends when this process is gone, however it went."""
    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.CreateJobObjectW.restype = ctypes.c_void_p
    job = ctypes.c_void_p(kernel32.CreateJobObjectW(None, None))
    limits = (ctypes.c_uint32 * 36)()  # JOBOBJECT_EXTENDED_LIMIT_INFORMATION
    limits[4] = 0x2000 | 0x1000  # KILL_ON_JOB_CLOSE, and what the game starts itself stays outside.
    if not (kernel32.SetInformationJobObject(job, 9, limits, 144)
            and kernel32.AssignProcessToJobObject(job, ctypes.c_void_p(int(game._handle)))):
        print("the game may stay when this is stopped:", ctypes.get_last_error())
    return job


def parse_keys(text):
    events = []
    for entry in filter(None, (text or "").split(",")):
        at, _, key = entry.strip().partition(":")
        key, _, hold = key.partition("*")
        events += [(float(at), key, True), (float(at) + float(hold or 0.15), key, False)]
    return sorted(events, key=lambda e: e[0])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--seconds", type=float, default=50)
    parser.add_argument("--every", type=float, default=5)
    parser.add_argument("--keys")
    parser.add_argument("--cwd")
    parser.add_argument("--live", action="store_true")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command[1:] if args.command[:1] == ["--"] else args.command
    args.out.mkdir(parents=True, exist_ok=True)

    events, shots, titles = parse_keys(args.keys), [], []
    commands = args.out / "commands"
    commands.write_text("", "utf-8")
    obeyed, leaving, held, until = 0, False, set(), {}
    with open(args.out / "stdout.log", "wb") as log:
        start = time.monotonic()
        headless = "--headless" in command
        game = subprocess.Popen(command, cwd=args.cwd, stdout=log, stderr=subprocess.STDOUT,
                                creationflags=subprocess.CREATE_NO_WINDOW if headless else 0)
        (args.out / "game.json").write_text(json.dumps({"pid": game.pid, "headless": headless}), "utf-8")
        camera = Camera(Path(args.cwd or ".") / "user/screenshots" if headless else None)
        job = end_with_us(game)  # noqa: F841 (lives as long as this process)
        next_shot, previous = args.every, None
        try:
            while (now := time.monotonic() - start) < args.seconds and game.poll() is None and not leaving:
                hwnd = find_window(game.pid, headless)
                camera.look()
                lines = commands.read_text("utf-8").split(chr(10))[:-1] if args.live else []
                for line in lines[obeyed:]:
                    if line == "quit":
                        leaving = True
                    elif line.startswith("mouse "):
                        if hwnd:
                            send_motion(hwnd, *map(int, line.split()[1:]))
                    elif line == "reload":
                        if hwnd:
                            user32.PostMessageW(hwnd, WM_SETTINGS, 0, 0)
                    elif line.startswith("text "):
                        if hwnd:
                            send_text(hwnd, line[5:])
                    elif line.startswith("point "):
                        if hwnd:
                            user32.PostMessageW(hwnd, WM_POINTER, *map(int, line.split()[1:]))
                    elif line.startswith("hold "):  # Down for that long. The same line again makes it longer.
                        _, key, seconds = line.split()
                        if hwnd and key not in until:
                            send_key(hwnd, key, True)
                        until[key] = now + float(seconds)
                    elif line.startswith("chapter "):
                        if hwnd:
                            user32.PostMessageW(hwnd, WM_CHAPTER, CHAPTERS[line.split()[1]], 0)
                    elif line.startswith("shot "):
                        def keep(image, name=line[5:]):
                            unfinished = args.out / "unfinished"
                            image.save(unfinished, "PNG", compress_level=1)
                            unfinished.replace(args.out / (name + ".png"))
                        if hwnd:
                            camera.take(hwnd, keep)
                    else:
                        try:  # Keys with commas between them go down together.
                            pressed = parse_keys(",".join(f"{now}:{key}" for key in line.split(",")))
                        except ValueError:
                            print("not understood:", line, file=sys.stderr)
                            continue
                        events = sorted(events + pressed, key=lambda e: e[0])
                obeyed = len(lines)
                for key in [key for key, end in until.items() if end <= now]:
                    del until[key]
                    if hwnd:
                        send_key(hwnd, key, False)
                while events and events[0][0] <= now:
                    _, key, down = events.pop(0)
                    if hwnd:
                        if down and key in held:
                            send_key(hwnd, key, False)  # Two quick presses, not one long one.
                        send_key(hwnd, key, down)
                        (held.add if down else held.discard)(key)
                if now >= next_shot:
                    next_shot += args.every

                    def note(image, now=now):
                        nonlocal previous
                        name = f"{now:05.1f}s.png"
                        image.save(args.out / name)
                        small = image.convert("L").resize((160, 90))
                        moved = ImageStat.Stat(ImageChops.difference(small, previous)).mean[0] if previous else None
                        previous = small
                        stat = ImageStat.Stat(small)
                        shots.append({"file": name, "mean": round(stat.mean[0], 1),
                                      "contrast": round(stat.stddev[0], 1),
                                      "change": moved and round(moved, 2)})
                        titles.append(title(hwnd))
                    if hwnd:
                        camera.take(hwnd, note)
                time.sleep(0.02)
            code = game.poll()
        finally:
            if game.poll() is None:
                game.kill()
                game.wait()
    report = {"ran_seconds": round(time.monotonic() - start, 1),
              "exited_by_itself": code is not None, "exit_code": code, "shots": shots, "titles": titles[-3:]}
    (args.out / "report.json").write_text(json.dumps(report, indent=1), encoding="utf-8")
    print(json.dumps(report, indent=1))
    return 1 if code else 0


if __name__ == "__main__":
    sys.exit(main())
