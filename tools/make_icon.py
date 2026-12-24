"""Makes src/macview.ico from tools/icon.jpg. Needs Pillow: python tools/make_icon.py [preview.png]
Below 48 pixels the picture's detail turns to mush, so those sizes get a simple drawing of the same thing."""
import math
import sys
from pathlib import Path
from PIL import Image, ImageDraw, ImageEnhance

N = 1024  # everything is made at this size and scaled down
here = Path(__file__).parent

def gradient(top, bottom):
    g = Image.new("RGBA", (1, N))
    for y in range(N):
        g.putpixel((0, y), tuple(round(a + (b - a) * y / (N - 1)) for a, b in zip(top, bottom)) + (255,))
    return g.resize((N, N))

def tile(im, pad):
    m = Image.new("L", (N, N)); ImageDraw.Draw(m).rounded_rectangle((pad, pad, N - pad, N - pad), 200, fill=255)
    out = Image.new("RGBA", (N, N)); out.paste(im, (0, 0), m); return out

def picture():
    im = Image.open(here / "icon.jpg").convert("RGB").crop((86, 70, 678, 662)).resize((N, N), Image.LANCZOS)
    return tile(ImageEnhance.Brightness(im).enhance(1.12), 16)

def simple(px):
    im = tile(gradient((30, 54, 78), (12, 24, 48)), 0)
    line = max(84, 1.5 * N / px)  # never thinner than a pixel and a half
    glow = gradient((104, 240, 232), (72, 116, 255))
    m = Image.new("L", (N, N)); d = ImageDraw.Draw(m)
    d.rounded_rectangle((110, 170, 914, 740), 110, fill=255)
    d.rounded_rectangle((110 + line, 170 + line, 914 - line, 740 - line), 40, fill=0)
    d.rectangle((452, 735, 572, 830), fill=255); d.rounded_rectangle((320, 800, 704, 800 + line), 30, fill=255)
    im.paste(glow, (0, 0), m)
    # the waves
    d = ImageDraw.Draw(im); cx, cy = 260 if px < 24 else 235, 455; w = int(line * 0.95)
    waves = [(180, 90, (225, 255, 252)), (420, 150, (70, 222, 232))] if px < 24 else [(150, 75, (225, 255, 252)), (315, 115, (70, 222, 232)), (480, 150, (96, 140, 255))]
    for r, half, c in waves:  # half: how far it reaches up and down, to stay clear of the frame
        a = math.degrees(math.asin(half / r)); d.arc((cx - r, cy - r, cx + r, cy + r), -a, a, fill=c, width=w)
    return im

sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
big = picture()
frames = [(simple(s) if s < 48 else big).resize((s, s), Image.LANCZOS) for s in sizes]
frames[-1].save(here.parent / "src" / "macview.ico", sizes=[(s, s) for s in sizes], append_images=frames[:-1])
if len(sys.argv) > 1:
    sheet = Image.new("RGB", (1300, 560), (243, 243, 243)); ImageDraw.Draw(sheet).rectangle((650, 0, 1300, 560), fill=(32, 32, 32))
    for ox in (0, 650):
        x = 16
        for f in (frames[-1], frames[6], frames[5], frames[3], frames[2], frames[0]):
            sheet.paste(f, (ox + x, 16), f); x += f.width + 16
        x = 16
        for i in (5, 3, 2, 0):  # enlarged, to judge the pixels
            f = frames[i].resize((144, 144), Image.NEAREST); sheet.paste(f, (ox + x, 300), f); x += 156
    sheet.save(sys.argv[1])
