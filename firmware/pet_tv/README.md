# pet_tv — the 320×240 "TV head" firmware

This is a second hardware target for Gloamind. The original [`pet_eye`](../pet_eye/)
runs on a 1.8" ST7735 (160×128). This one drives a 2.0" ST7789 in landscape
(320×240) and adds a body: four touch pads, two servos, and a set of
arcade-style boot / shutdown animations.

Everything is drawn from state, frame by frame, with no sprite sheets or GIFs —
the same idea as the original project.

## What is different from `pet_eye`

| | `pet_eye` | `pet_tv` |
|---|---|---|
| Panel | ST7735 1.8", 160×128 | ST7789 2.0", 320×240 landscape |
| Pixel size | 4 px per cell | 8 px per cell (40×30 cells) |
| Expressions | 25 | 28 |
| Touch | one pad | four pads: top / bottom / left cheek / right cheek |
| Motion | none | two-axis neck (pan + tilt servo) |
| Gaze | 12 directions, auto | 12 directions, auto + follow the touched cheek |
| Animation | blinking, mood blends | all of the above + dissolve, typewriter, CRT collapse |

## Interaction

| Action | Response |
|---|---|
| Touch top | look at you → lift head → smile |
| Touch bottom | flinch → tilt → squint |
| Touch left cheek | eyes look left (9 o'clock) |
| Touch right cheek | eyes look right (3 o'clock) |
| Release cheek | eyes return to centre, auto-gaze resumes |
| Hold top (or BOOT) 20 s | play the shutdown animation |

## The animations

- **Boot**: black background, `WELCOME` typed out letter by letter with
  red/cyan RGB-split edges, blinking `PRESS START`, loading bar.
- **Shutdown**: eyes dissolve into a grid → the Chinese line
  "不再聊一会儿了吗？" appears typewriter-style with uneven pauses and a
  blinking caret → hold → dissolve → `BYE` → black.
- **Typewriter pacing**: ordinary characters at 55 ms, a 220 ms beat after a
  comma, 340 ms after a full stop / question mark / exclamation mark. The caret
  stays solid while typing and only blinks during a pause — that is what makes
  it feel like someone is thinking rather than a fixed-speed reveal.
- **Chat zoom (preview)**: eyes shrink from 8 px per cell to 3 px and glide to
  the top-left corner while *still blinking and tracking gaze* — the frame is
  redrawn at the smaller scale, not a screenshot scaled down. Text is typed
  into the freed space. After 10 s of no input the eyes glide back and grow.

## Files

- `pet_tv.ino` — main sketch, commands, animations, touch, servos
- `pet_face.h` — state-driven eye renderer (the `PX` cell size is a runtime
  variable here, which is what makes smooth zoom possible)
- `moods.h` — 28 expression definitions
- `font_zh.h` — 32×32 dot matrix for the nine Chinese glyphs used in the
  shutdown line, generated from a browser canvas at build time

## Building

Compile with Arduino CLI, ESP32 core, and TFT_eSPI:

```
arduino-cli compile \
  --fqbn "esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,CDCOnBoot=cdc,PartitionScheme=app3M_fat9M_16MB" \
  firmware/pet_tv
```

The TFT_eSPI `User_Setup.h` must be configured for **ST7789, 320×240,
landscape** (see the repo's build guide for the pin mapping). Do not reuse the
`pet_eye` ST7735 setup — the panel will show noise.

Serial commands (115200): `m <n>` mood, `r 1/0` sequence on/off, `s` shutdown
animation, `v` zoom eyes to corner, `v 0` zoom back, `y` typewriter preview,
`f 0` hide FPS overlay.

## Hardware note

This variant has no backlight control pin, so the backlight draws current
even during the shutdown animation. To actually cut power, put a switch in
the 5 V line between the charger module and the board.
