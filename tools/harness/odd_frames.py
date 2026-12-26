"""Find single frames in a recording that don't fit between the ones before and after them.

    python odd_frames.py VIDEO [--top 12] [--sheet OUT.png]

A frame is odd where it differs from both of its neighbours while these look alike. The recording
should have every frame of the game. Also lists jumps of the camera and long waits between frames.
"""
import argparse
import subprocess

import numpy as np
from PIL import Image

WIDTH, HEIGHT = 430, 180
TILE = 10


def frames(path):
    process = subprocess.Popen(["ffmpeg", "-loglevel", "error", "-hwaccel", "auto", "-i", path, "-fps_mode",
                                "passthrough", "-vf", f"scale={WIDTH}:{HEIGHT}:flags=area", "-f", "rawvideo",
                                "-pix_fmt", "rgb24", "-"], stdout=subprocess.PIPE)
    size = WIDTH * HEIGHT * 3
    while len(data := process.stdout.read(size)) == size:
        yield np.frombuffer(data, np.uint8).reshape(HEIGHT, WIDTH, 3)


def times(path):
    text = subprocess.run(["ffprobe", "-v", "error", "-select_streams", "v", "-show_entries", "packet=pts_time",
                           "-of", "csv=p=0", path], capture_output=True, text=True, check=True).stdout
    return np.sort([float(line.strip(",")) for line in text.split()])


def tiles(difference):
    shape = HEIGHT // TILE, TILE, WIDTH // TILE, TILE
    return difference.reshape(shape).mean((1, 3))


def shift(a, b):
    """How far the picture moved between two spectra, in pixels of the small picture."""
    cross = a * np.conj(b)
    peak = np.fft.irfft2(cross / (np.abs(cross) + 1e-6), (HEIGHT, WIDTH))
    y, x = np.unravel_index(np.argmax(peak), peak.shape)
    return (x + WIDTH // 2) % WIDTH - WIDTH // 2, (y + HEIGHT // 2) % HEIGHT - HEIGHT // 2


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("video")
    parser.add_argument("--top", type=int, default=12)
    parser.add_argument("--sheet")
    args = parser.parse_args()

    at = times(args.video)
    window = np.outer(np.hanning(HEIGHT), np.hanning(WIDTH))
    last = []
    odd, spots, means, moves = [0.0], [(0, 0)], [], []
    spectrum = None
    for frame in frames(args.video):
        frame = frame.astype(np.int16)
        means.append(frame.mean())
        gray = frame.mean(2)
        now = np.fft.rfft2((gray - gray.mean()) * window)
        moves.append(shift(now, spectrum) if spectrum is not None else (0, 0))
        spectrum = now
        last.append(frame)
        if len(last) == 3:
            a, b, c = last
            before, after = tiles(np.abs(b - a).mean(2)), tiles(np.abs(c - b).mean(2))
            across = tiles(np.abs(c - a).mean(2))
            score = np.minimum(before, after) - across
            odd.append(float(score.max()))
            spots.append(np.unravel_index(np.argmax(score), score.shape))
            last.pop(0)
    odd, moves, means = np.array(odd), np.array(moves), np.array(means)
    wait = np.diff(at) * 1000
    print(f"{len(means)} frames, median wait {np.median(wait):.1f} ms, longest "
          + ", ".join(f"{wait[i]:.0f} ms at {at[i]:.2f} s" for i in np.argsort(-wait)[:5]))
    print(f"oddness: median {np.median(odd):.1f}, 99 % {np.percentile(odd, 99):.1f}")
    chosen = []
    for i in np.argsort(-odd):
        if all(abs(i - other) > 3 for other in chosen):
            chosen.append(int(i))
        if len(chosen) == args.top:
            break
    for i in chosen:
        y, x = spots[i]
        print(f"  frame {i} at {at[i]:.3f} s: {odd[i]:.1f} at ({x * TILE / WIDTH:.0%}, {y * TILE / HEIGHT:.0%}), "
              f"brightness {means[max(i - 1, 0)]:.1f} {means[i]:.1f} {means[min(i + 1, len(means) - 1)]:.1f}, "
              f"moves {[tuple(int(v) for v in m) for m in moves[max(i - 1, 0):i + 3]]}")
    back = [i for i in range(2, len(moves) - 1)
            if np.dot(moves[i], moves[i - 1]) < 0 and np.dot(moves[i], moves[i + 1]) < 0
            and np.abs(moves[i]).max() > 1]
    print("the camera jumps back for a frame:", [f"{at[i]:.3f}" for i in back][:30], len(back))
    if args.sheet:
        picks = sorted(chosen[:6])
        wanted = {i + k for i in picks for k in (-1, 0, 1)}
        kept = {i: frame.copy() for i, frame in enumerate(frames(args.video)) if i in wanted}
        sheet = Image.new("RGB", (WIDTH * 3 + 8, (HEIGHT + 4) * len(picks)))
        for row, i in enumerate(picks):
            for column, k in enumerate((-1, 0, 1)):
                if i + k in kept:
                    sheet.paste(Image.fromarray(kept[i + k]), (column * (WIDTH + 4), row * (HEIGHT + 4)))
        sheet.save(args.sheet)


if __name__ == "__main__":
    main()
