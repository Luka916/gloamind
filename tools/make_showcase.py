#!/usr/bin/env python3
"""
Generate pixel-art showcase assets for Gloamind.

The glyphs come straight out of firmware/pet_eye/font_bin.h — the same 16x16
Unifont bitmap the ESP32 draws — so the text in these GIFs is the text the
firmware would actually put on a 160x128 panel. Everything is drawn at panel
resolution (160x128) and scaled up with nearest-neighbour at the very end.
"""

import re
from pathlib import Path
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]
FONT_H = ROOT / "firmware" / "pet_eye" / "font_bin.h"
OUT = ROOT / "docs" / "images"

W, H = 160, 128
SCALE = 3

BG      = (9, 13, 20)
EYE     = (118, 255, 168)
EYE_DIM = (38, 112, 78)
TEXT    = (206, 255, 224)
ACCENT  = (92, 202, 255)
CURSOR  = (255, 255, 255)
PANEL   = (18, 26, 36)


# ---------------------------------------------------------------- font ------
def load_glyphs():
    src = FONT_H.read_text(encoding="utf-8")
    idx = re.search(r"FONT_INDEX\[FONT_N\]\s*=\s*\{(.*?)\};", src, re.S).group(1)
    bits = re.search(r"FONT_BITS\[FONT_N \* FONT_BYTES\]\s*=\s*\{(.*?)\};", src, re.S).group(1)
    codes = [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", idx)]
    data = [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]{2}\b", bits)]
    assert len(codes) == len(data) // 32, (len(codes), len(data))

    glyphs = {}
    for n, cp in enumerate(codes):
        raw = data[n * 32:(n + 1) * 32]
        on = [[bool(raw[r * 2 + c // 8] & (1 << (7 - (c % 8)))) for c in range(16)]
              for r in range(16)]
        cols = [any(on[r][c] for r in range(16)) for c in range(16)]
        if not any(cols):
            glyphs[cp] = (on, 0, 0, 4)          # blank, advance 4
            continue
        x0 = cols.index(True)
        x1 = 15 - cols[::-1].index(True)
        glyphs[cp] = (on, x0, x1, max(1, x1 - x0 + 2))
    return glyphs


GLYPHS = load_glyphs()


def text_width(s):
    return sum(GLYPHS.get(ord(ch), GLYPHS[32])[3] for ch in s)


def draw_text(draw, x, y, s, color=TEXT, scale=1):
    cx = x
    for ch in s:
        g = GLYPHS.get(ord(ch), GLYPHS[63])
        on, x0, x1, adv = g
        for r in range(16):
            for c in range(x0, x1 + 1):
                if on[r][c]:
                    px, py = cx + (c - x0) * scale, y + r * scale
                    draw.rectangle([px, py, px + scale - 1, py + scale - 1], fill=color)
        cx += adv * scale
    return cx


def centered_text(draw, y, s, color=TEXT):
    return draw_text(draw, (W - text_width(s)) // 2, y, s, color)


# ---------------------------------------------------------------- face ------
def eye_rect(draw, px, cx, cy, px_size, openness=1.0, look=(0, 0), color=EYE):
    """Two blocky vertical eyes. px_size is the cell size: 4 = full, 2 = corner."""
    gap = 4 * px_size
    ew = 5 * px_size
    eh = max(1, int(round(10 * px_size * openness)))
    total = ew * 2 + gap
    left = int(round(cx - total / 2))
    top = int(round(cy - eh / 2))
    dx = int(look[0] * px_size * 0.7)
    dy = int(look[1] * px_size * 0.4)
    for ex in (left, left + ew + gap):
        draw.rectangle([ex, top, ex + ew - 1, top + eh - 1], fill=color)
        # a darker pupil block, one cell in, gives the pixel face its gaze
        pw = max(px_size, ew - 2 * px_size)
        ph = max(px_size, eh // 3)
        gx = ex + px_size + dx
        gy = top + (eh - ph) // 2 + dy
        gx = max(ex, min(ex + ew - pw, gx))
        gy = max(top, min(top + eh - ph, gy))
        draw.rectangle([gx, gy, gx + pw - 1, gy + ph - 1], fill=EYE_DIM)


def wave(draw, t, active):
    base = 120
    for x in range(8, W - 8, 4):
        if active:
            h = 2 + int(3 * abs((x + t * 3) % 17) / 17.0)
        else:
            h = 1
        draw.rectangle([x, base - h, x + 1, base + h], fill=ACCENT if active else EYE_DIM)


def blink_at(frame_period, t):
    """A 3-frame blink roughly every 3.5 s."""
    return int(t * 1000 / frame_period) % 35 in (0, 1, 2)


# ------------------------------------------------------------ dialogue ------
LINES = [
    ["HELLO, HUMAN.", "I AM AN AGENT.", "HOW CAN I HELP?"],
    ["I HEARD YOU.", "RUNNING A QUERY.", "ONE MOMENT."],
    ["SIGNAL LOCKED.", "I SEE YOUR REQUEST.", "SAY THE WORD."],
    ["THINKING IN PIXELS.", "GIVE ME A SECOND.", "ALMOST THERE."],
    ["TASK COMPLETE.", "ANYTHING ELSE?", "I AM STILL HERE."],
]

FPS = 12
HOLD = 1.1          # seconds per visible line
TALK_SECONDS = 0.7 + len(LINES[0]) * HOLD + 0.9


def dialogue_frames():
    frames = []
    total_lines = len(LINES[0])
    # zoom progress: 0 = full-size centre, 1 = small in corner
    zoom_steps = 9

    for step in range(zoom_steps):
        z = step / (zoom_steps - 1)
        im = Image.new("RGB", (W, H), BG)
        d = ImageDraw.Draw(im)
        px = 4 if z < 0.5 else 3 if z < 0.85 else 2
        cx = 80 + (28 - 80) * z
        cy = 64 + (26 - 64) * z
        eye_rect(d, px, cx, cy, px, look=(0, 0))
        frames.append(im)

    for li, line in enumerate(LINES[0]):
        # reveal characters one at a time
        for ch_n in range(1, len(line) + 1):
            for _ in range(3):
                im = Image.new("RGB", (W, H), BG)
                d = ImageDraw.Draw(im)
                eye_rect(d, 2, 28, 26, 2, look=(0.2 if ch_n % 5 == 0 else 0, 0))
                shown = line[:ch_n]
                draw_text(d, 8, 52 + li * 16, shown, TEXT)
                if len(shown) < len(line):
                    d.rectangle([8 + text_width(shown) + 1, 52 + li * 16,
                                 8 + text_width(shown) + 4, 66 + li * 16], fill=CURSOR)
                wave(d, ch_n, True)
                frames.append(im)
        # hold the finished line
        for k in range(int(HOLD * FPS) - 3):
            im = Image.new("RGB", (W, H), BG)
            d = ImageDraw.Draw(im)
            blink = blink_at(int(1000 / FPS), (li * HOLD + k / FPS))
            eye_rect(d, 2, 28, 26, 2, openness=0.15 if blink else 1.0)
            draw_text(d, 8, 52 + li * 16, line, TEXT)
            wave(d, k, False)
            frames.append(im)

    # read pause, then float back out
    for k in range(int(0.9 * FPS)):
        im = Image.new("RGB", (W, H), BG)
        d = ImageDraw.Draw(im)
        eye_rect(d, 2, 28, 26, 2, look=(0, 0))
        for li, line in enumerate(LINES[0]):
            draw_text(d, 8, 52 + li * 16, line, TEXT)
        wave(d, k, False)
        frames.append(im)

    for step in range(zoom_steps):
        z = 1 - step / (zoom_steps - 1)
        im = Image.new("RGB", (W, H), BG)
        d = ImageDraw.Draw(im)
        px = 4 if z < 0.5 else 3 if z < 0.85 else 2
        cx = 80 + (28 - 80) * z
        cy = 64 + (26 - 64) * z
        eye_rect(d, px, cx, cy, px)
        frames.append(im)
    return frames


# ------------------------------------------------------- expressions --------
EXPR = [
    ("normal", 1.0, (0, 0)), ("happy", 0.85, (0, 0)), ("sleep", 0.12, (0, 0)),
    ("think", 1.0, (-0.5, 0.2)), ("surprise", 1.3, (0, 0)), ("peek", 1.0, (-0.8, 0)),
    ("angry", 0.8, (0, 0)), ("love", 1.0, (0, 0)), ("confused", 1.0, (0.6, -0.2)),
    ("glitch", 1.0, (0, 0.4)),
]


def expression_frames():
    frames = []
    for name, openness, look in EXPR:
        for k in range(10):
            im = Image.new("RGB", (W, H), BG)
            d = ImageDraw.Draw(im)
            eye_rect(d, 2, 28, 26, 2, openness=openness, look=look)
            d.rectangle([6, 58, 92, 59], fill=PANEL)
            draw_text(d, 8, 66, name.upper(), ACCENT)
            wave(d, k, k < 6)
            frames.append(im)
    return frames


def save_gif(frames, path, duration):
    big = [f.resize((W * SCALE, H * SCALE), Image.NEAREST).convert("P", palette=Image.ADAPTIVE, colors=16)
           for f in frames]
    big[0].save(path, save_all=True, append_images=big[1:], duration=duration,
                loop=0, optimize=True, disposal=2)
    print(f"  {path.name}: {len(frames)} frames, {path.stat().st_size // 1024} KB")


def save_png(img, path):
    img.resize((W * SCALE, H * SCALE), Image.NEAREST).save(path, optimize=True)
    print(f"  {path.name}: {path.stat().st_size // 1024} KB")


if __name__ == "__main__":
    print("Rendering dialogue GIF …")
    save_gif(dialogue_frames(), OUT / "talking.gif", int(1000 / FPS))

    print("Rendering expression GIF …")
    save_gif(expression_frames(), OUT / "expressions.gif", 110)

    print("Rendering stills …")
    hero = Image.new("RGB", (W, H), BG)
    hd = ImageDraw.Draw(hero)
    eye_rect(hd, 4, 80, 56, 4)
    centered_text(hd, 100, "GLOAMIND", TEXT)
    save_png(hero, OUT / "hero.png")

    still = Image.new("RGB", (W, H), BG)
    sd = ImageDraw.Draw(still)
    eye_rect(sd, 2, 28, 26, 2)
    draw_text(sd, 8, 52, "HOW CAN I", TEXT)
    draw_text(sd, 8, 68, "HELP YOU?", TEXT)
    wave(sd, 3, True)
    save_png(still, OUT / "talk-still.png")
