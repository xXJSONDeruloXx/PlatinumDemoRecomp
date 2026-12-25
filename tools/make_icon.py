"""Draws the icon of the port: python make_icon.py OUT.ico [PREVIEW.png]"""
import sys

from PIL import Image, ImageDraw, ImageFilter

SIZE = 1024


def main():
    background = Image.new("RGBA", (SIZE, SIZE))
    draw = ImageDraw.Draw(background)
    for y in range(SIZE):
        part = y / SIZE
        draw.line([(0, y), (SIZE, y)], (int(10 + 10 * part), int(22 + 46 * part), int(44 + 46 * part), 255))
    mask = Image.new("L", (SIZE, SIZE))
    ImageDraw.Draw(mask).rounded_rectangle((24, 24, SIZE - 24, SIZE - 24), 210, 255)

    # A cut crystal: five points, split into faces of different brightness.
    top, bottom, left, right = (512, 130), (512, 894), (292, 440), (732, 440)
    inner_left, inner_right = (430, 480), (610, 480)
    faces = [((top, left, inner_left), (255, 226, 120)), ((top, inner_left, inner_right), (255, 250, 214)),
             ((top, inner_right, right), (238, 186, 62)), ((left, bottom, inner_left), (232, 172, 48)),
             ((inner_left, bottom, inner_right), (255, 214, 96)), ((inner_right, bottom, right), (178, 116, 22))]
    glow = Image.new("RGBA", (SIZE, SIZE))
    ImageDraw.Draw(glow).polygon([top, right, bottom, left], (255, 206, 90, 210))
    background.alpha_composite(glow.filter(ImageFilter.GaussianBlur(95)))
    draw = ImageDraw.Draw(background)
    for points, color in faces:
        draw.polygon(points, color + (255,))
    icon = Image.new("RGBA", (SIZE, SIZE))
    icon.paste(background, mask=mask)
    icon.resize((256, 256), Image.LANCZOS).save(sys.argv[1], sizes=[(s, s) for s in (16, 24, 32, 48, 64, 128, 256)])
    if len(sys.argv) > 2:
        icon.resize((256, 256), Image.LANCZOS).save(sys.argv[2])


if __name__ == "__main__":
    main()
