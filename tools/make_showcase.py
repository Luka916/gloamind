#!/usr/bin/env python3
"""
Port of the real ESP32 renderer to Pillow. Nothing here is invented.

Source of every number:
  esp32/pet_eye/moods.h     MOOD_TABLE  - eye shapes (12 columns, top/bot per column)
  esp32/pet_eye/pet_face.h  drawEye()   - x/y rounding, edge rows, top glow, tone()
                            EYE_CL/CR/CY, g_px, g_eyeOxG/OyG, g_gazeDamp
  esp32/pet_eye/pet_eye.ino animZoomTick() - 4->2 px zoom, corner anchors
                            fontDraw()  - 16x16 Unifont, 1 bit per pixel
                            drawChatText() - 17px advance, 18px line, purple
                            drawWave()  - two sine layers, env = 1-u^2
  esp32/pet_eye/font_bin.h  FONT_INDEX / FONT_BITS

Output is 160x128 logic pixels (the real panel), scaled 3x with NEAREST.
"""
import math
import re
from pathlib import Path
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parents[1]
EYE = ROOT / "firmware" / "pet_eye"
OUT = ROOT / "docs" / "images"

W, H, SCALE = 160, 128, 3

# constants copied verbatim from pet_face.h / pet_eye.ino
PX_BIG, PX_SMALL = 4, 2
BIG_CX, BIG_CY = 80.0, 64.0
SMALL_CX, SMALL_CY = 28.0, 24.0
EYE_CL, EYE_CR, EYE_CY0 = 14.0, 26.0, 16.0
EYE_COLS = 12

TXT_LEFT, TXT_TOP = 3, 42
TXT_CW, TXT_LH, TXT_COLS = 17, 18, 9
TXT_COLOR = (185, 105, 255)          # spr.color565(185,105,255)

EYE_H, EYE_S, EYE_L = 146.0, 1.0, 0.56
GLOW_H, GLOW_S, GLOW_L = 146.0, 1.0, 0.92

STEP_MS = 1000.0 / 60.0


# ---------------------------------------------------------- parsers ---------
def load_moods():
    """MOOD_TABLE from moods.h - the exact arrays the firmware interpolates."""
    src = (EYE / "moods.h").read_text(encoding="utf-8")
    body = re.search(r"MOOD_TABLE\[MOOD_COUNT\]\s*=\s*\{(.*?)\n\};", src, re.S).group(1)
    pat = re.compile(
        r"\{\s*\{\{([^{}]+)\},\s*\{([^{}]+)\}\s*\},\s*"
        r"\{\{([^{}]+)\},\s*\{([^{}]+)\}\s*\},\s*"
        r"([-\d.]+),\s*([-\d.]+),\s*([-\d.]+),\s*([-\d.]+),\s*"
        r"([-\d.]+),\s*([-\d.]+),\s*(\w+)\s*\}", re.S)
    out = []
    for m in pat.finditer(body):
        arrs = [[float(v) for v in re.findall(r"[-\d.]+", g)] for g in m.group(1, 2, 3, 4)]
        out.append({
            "L": {"top": arrs[0], "bot": arrs[1]},
            "R": {"top": arrs[2], "bot": arrs[3]},
            "dx": float(m.group(5)), "dy": float(m.group(6)),
            "lx": float(m.group(7)), "rx": float(m.group(8)),
            "ldy": float(m.group(9)), "rdy": float(m.group(10)),
            "decor": m.group(11),
        })
    names = re.search(r"MOOD_NAMES\[MOOD_COUNT\]\s*=\s*\{(.*?)\};", src, re.S).group(1)
    names = [x.strip(' "\n') for x in names.split(",")]
    names = [n for n in names if n]
    assert len(out) == len(names), (len(out), len(names))
    return out, names


def load_glyphs():
    """FONT_INDEX / FONT_BITS from font_bin.h, exactly as fontFind/fontDraw use them."""
    src = (EYE / "font_bin.h").read_text(encoding="utf-8")
    idx = re.search(r"FONT_INDEX\[FONT_N\]\s*=\s*\{(.*?)\};", src, re.S).group(1)
    bits = re.search(r"FONT_BITS\[FONT_N \* FONT_BYTES\]\s*=\s*\{(.*?)\};", src, re.S).group(1)
    codes = [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", idx)]
    data = [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]{2}\b", bits)]
    assert len(codes) == len(data) // 32
    g = {}
    for n, cp in enumerate(codes):
        raw = data[n * 32:(n + 1) * 32]
        g[cp] = [[bool(raw[r * 2 + c // 8] & (1 << (7 - c % 8))) for c in range(16)]
                 for r in range(16)]
    return g


MOODS, MOOD_NAMES = load_moods()
GLYPHS = load_glyphs()


# ------------------------------------------------------------- colour ------
def hsl_to_rgb(h, s, l):
    """hslToRgb() in pet_face.h; h in degrees, returns 0..1."""
    h = h % 360.0
    c = (1.0 - abs(2.0 * l - 1.0)) * s
    x = c * (1.0 - abs((h / 60.0) % 2.0 - 1.0))
    m = l - c / 2.0
    seg = int(h / 60.0) % 6
    table = [(c, x, 0), (x, c, 0), (0, c, x),
             (0, x, c), (x, 0, c), (c, 0, x)]
    r, g, b = table[seg]
    return r + m, g + m, b + m


def tone(h, s, l, a):
    """hslTone(): hsla over black, so result is rgb * alpha."""
    r, g, b = hsl_to_rgb(h, s, l)
    return tuple(max(0, min(255, int(round(v * a * 255)))) for v in (r, g, b))


def eye_tone(a):
    return tone(EYE_H, EYE_S, EYE_L, a)


def glow_tone(br):
    return tone(GLOW_H, GLOW_S, min(0.97, GLOW_L * br), 0.97)


# ------------------------------------------------------- real drawEye ------
def draw_eye(d, shape, cx, dx=0.0, dy=0.0, bright=1.0, px=4, eye_cy=EYE_CY0,
             kw=1.0):
    """Line-for-line port of drawEye() in pet_face.h (no glitch/rainbow paths)."""
    cw = max(1, math.ceil(px * kw))
    valid = [i for i in range(EYE_COLS) if shape["top"][i] <= shape["bot"][i]]
    if not valid:
        return
    lo, hi = min(valid), max(valid)
    min_top = min(shape["top"][i] for i in valid)
    m_t = int(round(min_top + dy + eye_cy))

    for i in range(lo, hi + 1):
        t, b = shape["top"][i], shape["bot"][i]
        if t > b:
            continue
        edge_k = 0.58 if (i == lo or i == hi) else 1.0
        x = int(round((cx + (i - 6.0) * kw + dx) * px))
        y_t = int(round((t + dy + eye_cy) * px))
        y_b = int(round((b + dy + eye_cy) * px)) + px
        if y_b <= y_t:
            continue
        t0 = int(round(t + dy + eye_cy))
        b0 = int(round(b + dy + eye_cy))

        y, _row = y_t, t0
        if (b0 - t0) > 4 and t0 <= m_t + 1:
            d.rectangle([x, y_t, x + cw - 1, y_t + px - 1], fill=glow_tone(bright))
            y = y_t + px
            _row = t0 + 1
        if y >= y_b:
            continue
        d.rectangle([x, y, x + cw - 1, y_b - 1], fill=eye_tone(bright * edge_k))


def render_face(mood, zoom_t, bright=1.0):
    """zoom maths from animZoomTick() plus the two drawEye() calls in faceRender()."""
    px = PX_BIG - int(round((PX_BIG - PX_SMALL) * zoom_t))
    px = max(px, PX_SMALL)
    cx_t = BIG_CX + (SMALL_CX - BIG_CX) * zoom_t
    cy_t = BIG_CY + (SMALL_CY - BIG_CY) * zoom_t
    ox_g = cx_t / px - 20.0
    oy_g = cy_t / px - 16.0
    ecx_l, ecx_r, ecy = EYE_CL + ox_g, EYE_CR + ox_g, EYE_CY0 + oy_g

    im = Image.new("RGB", (W, H), (0, 0, 0))
    d = ImageDraw.Draw(im)
    draw_eye(d, mood["L"], ecx_l, mood["lx"], mood["ldy"], bright, px, ecy)
    draw_eye(d, mood["R"], ecx_r, mood["rx"], mood["rdy"], bright, px, ecy)
    return im


# ---------------------------------------------------- fontDraw / chat ------
def font_draw(d, cp, x, y, color):
    """fontDraw(): full 16x16 grid, bit15 = leftmost column."""
    g = GLYPHS.get(cp)
    if g is None:
        return
    for r in range(16):
        for c in range(16):
            if g[r][c]:
                d.point((x + c, y + r), fill=color)


def draw_chat(d, text, shown, cursor=True):
    """drawChatText(): 9 glyphs per row, 17px advance, 18px line, purple."""
    last = None
    for i in range(min(shown, len(text))):
        col, row = i % TXT_COLS, i // TXT_COLS
        x = TXT_LEFT + col * TXT_CW
        y = TXT_TOP + row * TXT_LH
        if y > H - 16:
            break
        font_draw(d, ord(text[i]), x, y, TXT_COLOR)
        last = (i, col, row)
    if cursor and last:
        _i, col, row = last
        x = TXT_LEFT + (col + 1) * TXT_CW - 4
        y = TXT_TOP + row * TXT_LH
        if y <= H - 16:
            d.rectangle([x, y + 2, x + 2, y + 14], fill=TXT_COLOR)
    return last is not None and shown < len(text)


def draw_wave(d, t_ms, listening, amp=5.0, span=58.0):
    """drawWave(): two layers, env = 1 - u^2, centred at (80,120)."""
    cx, cy = 80, 120
    phase = t_ms * 0.012
    for layer in range(2):
        col = (255, 90, 130) if layer == 0 else (120, 230, 180)
        freq = 0.14 + layer * 0.05
        off = layer * 1.7
        for dx in range(-int(span), int(span) + 1):
            u = dx / span
            env = 1.0 - u * u
            if env <= 0:
                continue
            a = amp * env * math.sin(dx * freq - phase + off)
            px, py = cx + dx, cy + int(round(a))
            if 0 <= px < W and 0 <= py < H:
                d.point((px, py), fill=col)
    if not listening:
        d.line([(cx - int(span), cy), (cx + int(span), cy)], fill=(180, 235, 255))


# ------------------------------------------------------------ animation ----
LINES = [
    "HELLO, HUMAN. I AM AN AGENT. HOW CAN I HELP?",
    "I HEARD YOU. RUNNING A QUERY. ONE MOMENT.",
    "TASK COMPLETE. ANYTHING ELSE? I AM STILL HERE.",
]
NORMAL = MOODS[0]


def zoom_frames(target, n=30):
    """animZoomTick(): k = 1 - 0.82^(stepMs*0.06), exponential approach."""
    z = 0.0 if target == 1.0 else 1.0
    out = []
    for _ in range(n):
        k = 1.0 - pow(0.82, STEP_MS * 0.06)
        z += (target - z) * k
        if abs(target - z) < 0.002:
            z = target
        out.append(render_face(NORMAL, z))
    return out


def talking_frames():
    frames = []
    for line in LINES:
        for _ in range(45):
            frames.append(render_face(NORMAL, 0.0))
        frames.extend(zoom_frames(1.0))
        shown = 0
        for step in range(len(line)):
            shown += 1
            for _ in range(3):
                im = render_face(NORMAL, 1.0)
                d = ImageDraw.Draw(im)
                draw_chat(d, line, shown)
                draw_wave(d, step * 60.0, True)
                frames.append(im)
        for k in range(90):
            im = render_face(NORMAL, 1.0)
            d = ImageDraw.Draw(im)
            draw_chat(d, line, len(line), cursor=(k // 12) % 2 == 0)
            draw_wave(d, k * 60.0, False)
            frames.append(im)
        frames.extend(zoom_frames(0.0))
    return frames


def expression_frames():
    out = []
    for m in MOODS:
        for k in range(30):
            im = render_face(m, 1.0)
            d = ImageDraw.Draw(im)
            draw_wave(d, k * 60.0, k < 18)
            out.append(im)
    return out


def save_gif(frames, path, every=5, duration=80):
    """Simulate at 60fps, sample at 12fps for the GIF."""
    pick = frames[::every]
    big = [f.resize((W * SCALE, H * SCALE), Image.NEAREST).convert(
        "P", palette=Image.ADAPTIVE, colors=16) for f in pick]
    big[0].save(path, save_all=True, append_images=big[1:], duration=duration,
                loop=0, optimize=True, disposal=2)
    print(f"  {path.name}: {len(pick)} frames, {path.stat().st_size // 1024} KB")


def save_png(img, path):
    img.resize((W * SCALE, H * SCALE), Image.NEAREST).save(path, optimize=True)
    print(f"  {path.name}: {path.stat().st_size // 1024} KB")


if __name__ == "__main__":
    print(f"porting {len(MOODS)} moods from moods.h, {len(GLYPHS)} glyphs from font_bin.h")
    save_gif(talking_frames(), OUT / "talking.gif")
    save_gif(expression_frames(), OUT / "expressions.gif")

    im = render_face(NORMAL, 1.0)
    d = ImageDraw.Draw(im)
    draw_chat(d, LINES[0][:9], 9)
    draw_wave(d, 300, True)
    save_png(im, OUT / "talk-still.png")
    save_png(render_face(NORMAL, 0.0), OUT / "hero.png")
