"""Generate pixel-art Bunny Face sprite parts, C header, expression sheet PNG, and animated GIF (v0.5.0).

The round 360x360 LCD IS Bé Thỏ's face inside the 3D-printed bunny head (ears and body are physical).
All critical features stay inside the configurable safe diameter (default 300 px, R=150 px).

Outputs:
  - firmware/main/assets/face_sprites.h  : Compact indexed pixel-art parts + RGB565/alpha palette
  - tools/preview_face_expressions.png   : 5x3 labeled showcase of all 15 screens/expressions
  - tools/preview_face_anim.gif          : Smooth 20 fps GIF (idle blink/glance, talking lip-flap, celebration)
"""

from __future__ import annotations

import math
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

OUT_DIR = Path(__file__).resolve().parent
HEADER_OUT = OUT_DIR.parent / "firmware" / "main" / "assets" / "face_sprites.h"

# Warm pixel-art Bé Thỏ face palette
PAL: dict[str, tuple[int, int, int, int] | None] = {
    ".": None,
    "o": (48, 36, 58, 255),       # soft dark plum outline / pupils / lashes
    "e": (32, 24, 44, 255),       # deep glossy eye core
    "h": (255, 255, 255, 255),    # crisp white eye sparkle / foam / teeth
    "w": (255, 246, 232, 255),    # warm cream bunny fur
    "s": (236, 218, 198, 255),    # soft fur shade / whisker shadow
    "p": (255, 178, 200, 255),    # pastel pink blush / nose highlight
    "r": (244, 126, 158, 255),    # rosy pink nose / tongue / bright blush
    "k": (218, 92, 126, 255),     # deep rose mouth interior
    "a": (255, 138, 66, 255),     # carrot orange
    "d": (222, 102, 42, 255),     # carrot shade / wood spoon
    "n": (72, 214, 126, 255),     # carrot leaf green
    "m": (106, 230, 184, 255),    # mint foam / sparkle / toothbrush
    "b": (118, 204, 250, 255),    # sky blue toothbrush handle / zzz
    "v": (186, 166, 250, 255),    # lavender thinking dot / zzz / sparkle
    "g": (255, 204, 52, 255),     # golden star / confetti
    "y": (254, 238, 132, 255),    # pale yellow sparkle
}

# Face fur background colors (warm, cozy, clean — no busy scenery)
FUR_DAY = (255, 246, 232, 255)      # #FFF6E8
FUR_EVENING = (248, 234, 216, 255)  # #F8EAD8
FUR_NIGHT = (232, 220, 206, 255)    # #E8DCCE (shown at dim 12% backlight)


def new_grid(w: int, h: int) -> list[list[str]]:
    return [["." for _ in range(w)] for _ in range(h)]


def put(g: list[list[str]], x: int, y: int, ch: str) -> None:
    if 0 <= y < len(g) and 0 <= x < len(g[0]):
        g[y][x] = ch


def fill_rect(g: list[list[str]], x0: int, y0: int, w: int, h: int, ch: str) -> None:
    for y in range(y0, y0 + h):
        for x in range(x0, x0 + w):
            put(g, x, y, ch)


def fill_oval(g: list[list[str]], cx: float, cy: float, rx: float, ry: float, ch: str) -> None:
    for y in range(len(g)):
        for x in range(len(g[0])):
            dx = (x - cx) / rx
            dy = (y - cy) / ry
            if dx * dx + dy * dy <= 1.0:
                g[y][x] = ch


def make_eye_grid(kind: str) -> list[list[str]]:
    """16x18 logical pixel eye (scaled 4x -> 64x72 px on LCD)."""
    g = new_grid(16, 18)

    if kind == "OPEN":
        fill_oval(g, 7.5, 9.0, 5.8, 7.0, "e")
        # Glossy large top-left highlight + small bottom-right glint
        fill_rect(g, 4, 4, 3, 3, "h")
        put(g, 7, 4, "h")
        put(g, 4, 7, "h")
        fill_rect(g, 10, 12, 2, 2, "h")
        # Subtle warm dark lash corners
        put(g, 2, 6, "o")
        put(g, 13, 6, "o")

    elif kind == "WIDE":
        fill_oval(g, 7.5, 9.0, 6.6, 7.8, "e")
        fill_rect(g, 4, 3, 4, 4, "h")
        put(g, 8, 4, "h")
        fill_rect(g, 10, 12, 2, 2, "h")
        put(g, 5, 13, "y")

    elif kind == "HALF":
        # Soft half-lidded / droopy eye (evening or mid-blink)
        fill_oval(g, 7.5, 10.5, 5.8, 5.2, "e")
        # Fur eyelid covering upper half + soft curved lash line
        fill_rect(g, 1, 2, 14, 7, ".")
        for x in range(2, 14):
            y = 8 if 4 <= x <= 11 else 9
            put(g, x, y, "o")
            put(g, x, y + 1, "o")
        fill_rect(g, 5, 10, 2, 2, "h")
        put(g, 10, 13, "h")

    elif kind == "CLOSED":
        # Cute peaceful curved sleeping eye (U-curve)
        pts = [
            (2, 9), (3, 10), (4, 11), (5, 12), (6, 12), (7, 12),
            (8, 12), (9, 12), (10, 12), (11, 11), (12, 10), (13, 9),
        ]
        for x, y in pts:
            put(g, x, y, "o")
            put(g, x, y + 1, "o")
        # Tiny cozy lash tips
        put(g, 1, 10, "o")
        put(g, 14, 10, "o")

    elif kind == "HAPPY":
        # Joyful curved ^ ^ eye
        pts = [
            (2, 12), (3, 10), (4, 9), (5, 8), (6, 7), (7, 7),
            (8, 7), (9, 7), (10, 8), (11, 9), (12, 10), (13, 12),
        ]
        for x, y in pts:
            put(g, x, y, "o")
            put(g, x, y + 1, "o")
            put(g, x, y + 2, "e")

    elif kind == "LOOK_UP":
        # Curious upward-gazing eye for Thinking
        fill_oval(g, 7.5, 7.5, 5.8, 6.4, "e")
        fill_rect(g, 5, 2, 3, 3, "h")
        put(g, 10, 9, "h")

    elif kind in ("DETERMINED_L", "DETERMINED_R"):
        # Symmetrical cute focused brow (\ on left, / on right) with consistent top-left eye glint
        fill_oval(g, 7.5, 10.0, 5.5, 5.8, "e")
        fill_rect(g, 4, 7, 3, 2, "h")
        put(g, 10, 12, "h")
        for i in range(11):
            bx = 2 + i
            by = (2 + i // 4) if kind == "DETERMINED_L" else (4 - i // 4)
            put(g, bx, by, "o")
            put(g, bx, by + 1, "o")

    elif kind in ("SAD_L", "SAD_R"):
        # Symmetrical gentle worried brow (/ on left, \ on right) with consistent top-left glint
        fill_oval(g, 7.5, 10.2, 5.5, 5.8, "e")
        fill_rect(g, 4, 7, 3, 3, "h")
        fill_rect(g, 9, 12, 2, 2, "h")
        for i in range(10):
            bx = 3 + i
            by = (4 - i // 4) if kind == "SAD_L" else (2 + i // 4)
            put(g, bx, by, "o")
            put(g, bx, by + 1, "o")

    return g


def make_mouth_grid(kind: str) -> list[list[str]]:
    """18x12 logical pixel mouth (scaled 4x -> 72x48 px on LCD)."""
    g = new_grid(18, 12)

    if kind == "SMILE":
        # Classic adorable bunny "w" / ":3" smile
        pts = [
            (2, 3), (3, 4), (4, 5), (5, 5), (6, 5), (7, 4), (8, 3),
            (9, 3), (10, 4), (11, 5), (12, 5), (13, 5), (14, 4), (15, 3),
        ]
        for x, y in pts:
            put(g, x, y, "o")
            put(g, x, y + 1, "o")

    elif kind == "OPEN_SMALL":
        fill_oval(g, 8.5, 5.5, 3.2, 2.8, "o")
        fill_oval(g, 8.5, 5.5, 2.1, 1.8, "k")
        put(g, 8, 6, "r")
        put(g, 9, 6, "r")

    elif kind == "OPEN_MED":
        fill_oval(g, 8.5, 5.8, 5.0, 4.2, "o")
        fill_oval(g, 8.5, 5.8, 3.9, 3.1, "k")
        fill_oval(g, 8.5, 7.4, 2.6, 1.6, "r")
        fill_rect(g, 7, 3, 4, 1, "h")

    elif kind == "OPEN_BIG":
        fill_oval(g, 8.5, 6.0, 6.4, 5.0, "o")
        fill_oval(g, 8.5, 6.0, 5.2, 3.9, "k")
        fill_oval(g, 8.5, 8.0, 3.6, 2.0, "r")
        fill_rect(g, 6, 3, 6, 1, "h")

    elif kind == "OH":
        # Listening small "o"
        fill_oval(g, 8.5, 5.5, 3.0, 3.2, "o")
        fill_oval(g, 8.5, 5.5, 1.8, 2.0, "k")
        put(g, 8, 6, "r")

    elif kind == "BIG_SMILE":
        # Big joyful open D-smile for Celebration
        fill_oval(g, 8.5, 4.8, 6.8, 5.6, "o")
        fill_oval(g, 8.5, 4.8, 5.6, 4.4, "k")
        fill_oval(g, 8.5, 7.4, 3.8, 2.0, "r")
        fill_rect(g, 1, 0, 16, 3, ".")
        fill_rect(g, 2, 2, 14, 1, "o")
        fill_rect(g, 5, 3, 8, 1, "h")

    elif kind == "SOFT_SAD":
        # Gentle tiny curve for initial Encouragement frame
        pts = [(4, 7), (5, 6), (6, 5), (7, 5), (8, 5), (9, 5), (10, 5), (11, 5), (12, 6), (13, 7)]
        for x, y in pts:
            put(g, x, y, "o")
            put(g, x, y + 1, "o")

    elif kind == "CHEW_1":
        # Cute munching mouth closed/puffed
        pts = [(3, 5), (4, 6), (5, 6), (6, 5), (7, 4), (8, 4), (9, 5), (10, 6), (11, 6), (12, 5), (13, 4), (14, 4)]
        for x, y in pts:
            put(g, x, y, "o")
            put(g, x, y + 1, "o")
        fill_rect(g, 13, 5, 2, 2, "p")

    elif kind == "CHEW_2":
        # Cute munching mouth mid-bite
        fill_oval(g, 8.5, 5.5, 4.2, 3.2, "o")
        fill_oval(g, 8.5, 5.5, 3.0, 2.1, "k")
        fill_rect(g, 7, 6, 4, 2, "r")
        put(g, 5, 5, "a")

    elif kind == "FOAM_1":
        # Sparkling foamy toothbrushing smile
        fill_rect(g, 3, 3, 12, 5, "o")
        fill_rect(g, 4, 4, 10, 3, "h")
        fill_rect(g, 2, 2, 3, 3, "m")
        fill_rect(g, 13, 6, 3, 3, "m")
        put(g, 3, 3, "h")
        put(g, 14, 7, "h")
        put(g, 8, 2, "h")

    elif kind == "FOAM_2":
        fill_rect(g, 3, 3, 12, 5, "o")
        fill_rect(g, 4, 4, 10, 3, "h")
        fill_rect(g, 13, 2, 3, 3, "m")
        fill_rect(g, 2, 6, 3, 3, "m")
        put(g, 14, 3, "h")
        put(g, 3, 7, "h")
        put(g, 9, 8, "h")

    elif kind == "YAWN":
        # Big cozy sleepy yawn oval with cute rosy tongue & tiny gleam
        fill_oval(g, 8.5, 5.6, 4.6, 5.1, "o")
        fill_oval(g, 8.5, 5.6, 3.4, 3.9, "k")
        fill_oval(g, 8.5, 7.6, 2.5, 1.9, "r")
        put(g, 6, 3, "h")
        put(g, 7, 3, "h")

    return g


def make_part_grids() -> dict[str, list[list[str]]]:
    parts: dict[str, list[list[str]]] = {}

    # Pink bunny nose (10x6 -> 40x24 px)
    nose = new_grid(10, 6)
    fill_oval(nose, 4.5, 2.5, 3.8, 2.2, "r")
    fill_rect(nose, 3, 1, 2, 1, "p")
    put(nose, 4, 5, "o")
    put(nose, 5, 5, "o")
    parts["NOSE"] = nose

    # Blush cheek (14x8 -> 56x32 px)
    blush = new_grid(14, 8)
    fill_oval(blush, 6.5, 3.5, 6.2, 3.4, "p")
    fill_oval(blush, 6.5, 3.5, 3.8, 2.0, "r")
    parts["BLUSH"] = blush

    # Cute pixel whiskers (8x6 -> 24x18 px at scale 3)
    whisk = new_grid(8, 6)
    fill_rect(whisk, 1, 1, 6, 1, "s")
    fill_rect(whisk, 0, 4, 7, 1, "s")
    parts["WHISKER"] = whisk

    # Carrot icon (12x12 -> 24x24 px at scale 2, or 36x36 at scale 3)
    carrot_rows = [
        ".......nn...",
        "......nnnn..",
        ".....nn.n...",
        "....oaaao...",
        "...oaagao...",
        "...oaaao....",
        "..oaagao....",
        "..oaaao.....",
        ".oaado......",
        ".oaaao......",
        ".oao........",
        "..o.........",
    ]
    parts["CARROT"] = [list(r) for r in carrot_rows]

    # Star icon (12x12)
    star_rows = [
        ".....oo.....",
        "....oyyo....",
        "....oyyo....",
        ".oooyggyo...",
        "oyyygggyyyo.",
        ".oyygggyyo..",
        "..oygggyo...",
        "..oyygyyo...",
        ".oyyo.oyyo..",
        ".oyo...oyo..",
        "..o.....o...",
        "............",
    ]
    parts["STAR"] = [list(r) for r in star_rows]

    # Toothbrush prop (18x6 -> 54x18 px at scale 3)
    brush = new_grid(18, 6)
    fill_rect(brush, 1, 0, 5, 3, "h")
    fill_rect(brush, 1, 0, 5, 1, "m")
    fill_rect(brush, 0, 3, 17, 2, "b")
    fill_rect(brush, 11, 3, 5, 2, "v")
    parts["BRUSH"] = brush

    # Zzz prop (14x12 -> 42x36 px at scale 3)
    zzz = new_grid(14, 12)
    # Small z
    for x, y in ((1, 7), (2, 7), (3, 7), (2, 8), (1, 9), (2, 9), (3, 9)):
        put(zzz, x, y, "v")
    # Big Z
    for x, y in ((6, 2), (7, 2), (8, 2), (9, 2), (10, 2), (9, 3), (8, 4), (7, 5), (6, 6), (7, 6), (8, 6), (9, 6), (10, 6)):
        put(zzz, x, y, "b")
    parts["ZZZ"] = zzz

    # Sparkle prop (9x9 -> 27x27 px at scale 3)
    spark = new_grid(9, 9)
    for d in range(9):
        put(spark, 4, d, "g")
        put(spark, d, 4, "g")
    fill_rect(spark, 3, 3, 3, 3, "y")
    put(spark, 4, 4, "h")
    parts["SPARKLE"] = spark

    # ---- Cute 12x12 Pixel-Art UI Icons (scale 2 -> 24x24 px) ----
    # Play triangle (plump sticker style, crisp on pastel & cream)
    parts["ICO_PLAY"] = [list(r) for r in [
        "............",
        "..ooo.......",
        "..ohmo......",
        "..ohmmo.....",
        "..ohmmmo....",
        "..ohmmmmo...",
        "..ohmmmmmo..",
        "..ohmmmmo...",
        "..ohmmmo....",
        "..ohmmo.....",
        "..ooo.......",
        "............",
    ]]

    # Pause bars
    parts["ICO_PAUSE"] = [list(r) for r in [
        "............",
        ".oooo..oooo.",
        ".ohao..ohao.",
        ".ohao..ohao.",
        ".oaho..oaho.",
        ".oaao..oaao.",
        ".oaao..oaao.",
        ".oaao..oaao.",
        ".oaao..oaao.",
        ".oaao..oaao.",
        ".oooo..oooo.",
        "............",
    ]]

    # Cute rosy microphone
    parts["ICO_MIC"] = [list(r) for r in [
        "....oooo....",
        "...ohppro...",
        "...ohrrro...",
        "...oprrro...",
        "...oprrro...",
        ".o.orrrro.o.",
        ".o..oooo..o.",
        ".oo......oo.",
        "..oooooooo..",
        ".....oo.....",
        "...oooooo...",
        "............",
    ]]

    # Skip next (triangle + bar)
    parts["ICO_NEXT"] = [list(r) for r in [
        "............",
        ".oo.....ooo.",
        ".oho....oho.",
        ".ohao...oao.",
        ".ohaao..oao.",
        ".ohaaao.oao.",
        ".ohaaao.oao.",
        ".ohaao..oao.",
        ".ohao...oao.",
        ".oho....oao.",
        ".oo.....ooo.",
        "............",
    ]]

    # Skip prev (bar + left triangle)
    parts["ICO_PREV"] = [list(r) for r in [
        "............",
        ".ooo.....oo.",
        ".oho....oho.",
        ".oao...oaho.",
        ".oao..oaaho.",
        ".oao.oaaaho.",
        ".oao.oaaaho.",
        ".oao..oaaho.",
        ".oao...oaho.",
        ".oao....oho.",
        ".ooo.....oo.",
        "............",
    ]]

    # Chunky happy checkmark
    parts["ICO_CHECK"] = [list(r) for r in [
        "............",
        ".........oo.",
        "........ohno",
        ".......ohnno",
        ".oo...ohnno.",
        "ohno.ohnno..",
        "ohnnohnno...",
        ".ohnnnno....",
        "..onnno.....",
        "...ooo......",
        "............",
        "............",
    ]]

    # Cozy little house (rosy roof, cream walls, carrot door)
    parts["ICO_HOME"] = [list(r) for r in [
        ".....oo.....",
        "....orro....",
        "...orpppo...",
        "..orrrrrro..",
        ".orrrrrrrro.",
        "ooowwwwwwooo",
        "..owwwwwwo..",
        "..owwaawwo..",
        "..owwaawwo..",
        "..owwaawwo..",
        "..oooooooo..",
        "............",
    ]]

    # Speaker loud (sky cone + 2 waves)
    parts["ICO_VOL_HI"] = [list(r) for r in [
        ".....oo.....",
        "....obo..o..",
        "...obbo...o.",
        ".ooobbo.o.o.",
        ".ohbbbo..oo.",
        ".obbbbo..oo.",
        ".obbbbo..oo.",
        ".obbbbo.o.o.",
        ".ooobbo...o.",
        "...obbo..o..",
        "....obo.....",
        ".....oo.....",
    ]]

    # Speaker soft (1 wave)
    parts["ICO_VOL_LO"] = [list(r) for r in [
        ".....oo.....",
        "....obo.....",
        "...obbo.....",
        ".ooobbo.o...",
        ".ohbbbo..o..",
        ".obbbbo..o..",
        ".obbbbo..o..",
        ".obbbbo.o...",
        ".ooobbo.....",
        "...obbo.....",
        "....obo.....",
        ".....oo.....",
    ]]

    # Speaker mute (rosy x)
    parts["ICO_VOL_MUTE"] = [list(r) for r in [
        "....oo......",
        "...obo......",
        "..obbo......",
        "ooobbo.r..r.",
        "ohbbbo..rr..",
        "obbbbo..rr..",
        "obbbbo.r..r.",
        "ooobbo......",
        "..obbo......",
        "...obo......",
        "....oo......",
        "............",
    ]]

    # Left-right swipe arrows (for gesture hint)
    parts["ICO_ARROWS_LR"] = [list(r) for r in [
        "............",
        "............",
        "...o....o...",
        "..oo....oo..",
        ".oaoooooao..",
        "oaaaaaaaaao.",
        "oaaaaaaaaao.",
        ".oaoooooao..",
        "..oo....oo..",
        "...o....o...",
        "............",
        "............",
    ]]

    # Up-down swipe arrows (for volume hint)
    parts["ICO_ARROWS_UD"] = [list(r) for r in [
        ".....oo.....",
        "....obbo....",
        "...obbbbo...",
        "..oobbbboo..",
        "....obbo....",
        "....obbo....",
        "....obbo....",
        "....obbo....",
        "..oobbbboo..",
        "...obbbbo...",
        "....obbo....",
        ".....oo.....",
    ]]

    # Cozy crescent moon (sleep icon, 12x12)
    parts["ICO_MOON"] = [list(r) for r in [
        "....oooo....",
        "..ooyggo..h.",
        ".oyyggo.....",
        ".oyggo...o..",
        "oyyggo......",
        "oygggo......",
        "oygggo......",
        "oyygggo...o.",
        ".oyggggooo..",
        ".ooygggggo..",
        "...oooooo...",
        "............",
    ]]

    # Classic crisp power icon (power off, 12x12)
    parts["ICO_POWER"] = [list(r) for r in [
        ".....oo.....",
        "....orho....",
        "..oo.or.oo..",
        ".orroororro.",
        "oroo.or.ooro",
        "oro..oo..oro",
        "oro......oro",
        "oro......oro",
        ".oro....oro.",
        ".ooroooooor.",
        "...oooooo...",
        "............",
    ]]

    # ---- 16x10 Pixel-Art Battery & USB Plug Icons (scale 2 -> 32x20, scale 3 -> 48x30) ----
    def make_battery_icon(fill_cols: int, top_ch: str, body_ch: str, bolt: bool = False) -> list[list[str]]:
        g = new_grid(16, 10)
        # Outer dark-plum rounded shell
        fill_rect(g, 1, 0, 12, 1, "o")
        fill_rect(g, 1, 9, 12, 1, "o")
        fill_rect(g, 0, 1, 1, 8, "o")
        fill_rect(g, 13, 1, 1, 8, "o")
        # Cream inner rim so icon pops on both cream bunny face and dark parent screen
        fill_rect(g, 1, 1, 12, 8, "w")
        # Positive battery terminal nub (right side)
        fill_rect(g, 14, 3, 2, 4, "o")
        put(g, 14, 4, "h")
        put(g, 14, 5, "w")
        # Fill level inside cols 2..11 (10 px wide), rows 2..7 (6 px tall)
        fc = max(0, min(10, fill_cols))
        if fc > 0:
            fill_rect(g, 2, 2, fc, 1, top_ch)
            fill_rect(g, 2, 3, fc, 5, body_ch)
        if bolt:
            # Bold golden lightning bolt centered over the battery body with dark outline
            bolt_outline = [
                (7, 0), (8, 0), (9, 0),
                (6, 1), (9, 1),
                (5, 2), (9, 2),
                (4, 3), (9, 3), (10, 3),
                (4, 4), (10, 4),
                (4, 5), (5, 5), (9, 5),
                (5, 6), (8, 6),
                (5, 7), (7, 7),
                (5, 8), (6, 8), (7, 8),
                (5, 9), (6, 9),
            ]
            for bx, by in bolt_outline:
                put(g, bx, by, "o")
            bolt_fill = [
                (7, 1, "y"), (8, 1, "g"),
                (6, 2, "y"), (7, 2, "g"), (8, 2, "g"),
                (5, 3, "y"), (6, 3, "g"), (7, 3, "g"), (8, 3, "g"),
                (5, 4, "g"), (6, 4, "y"), (7, 4, "g"), (8, 4, "g"), (9, 4, "g"),
                (6, 5, "g"), (7, 5, "g"), (8, 5, "g"),
                (6, 6, "g"), (7, 6, "g"),
                (6, 7, "g"),
            ]
            for bx, by, ch in bolt_fill:
                put(g, bx, by, ch)
        return g

    parts["ICO_BAT_FULL"] = make_battery_icon(10, "m", "n", bolt=False)
    parts["ICO_BAT_HIGH"] = make_battery_icon(8, "m", "n", bolt=False)
    parts["ICO_BAT_MED"] = make_battery_icon(5, "y", "g", bolt=False)
    parts["ICO_BAT_LOW"] = make_battery_icon(3, "g", "a", bolt=False)
    parts["ICO_BAT_CRIT"] = make_battery_icon(2, "p", "k", bolt=False)
    parts["ICO_BAT_CHG_1"] = make_battery_icon(3, "m", "n", bolt=True)
    parts["ICO_BAT_CHG_2"] = make_battery_icon(5, "m", "n", bolt=True)
    parts["ICO_BAT_CHG_3"] = make_battery_icon(8, "m", "n", bolt=True)
    parts["ICO_BAT_CHG_4"] = make_battery_icon(10, "m", "n", bolt=True)

    # Cute 16x10 two-prong USB power plug (sky blue + cream shine)
    parts["ICO_USB_PLUG"] = [list(r) for r in [
        "................",
        ".....oooooo.....",
        ".oooohbbbbbo....",
        ".ohhhobbbbbbo...",
        ".ooo.obbbbbbooo.",
        ".ooo.obbbbbbooo.",
        ".ohhhobbbbbbo...",
        ".oooohbbbbbo....",
        ".....oooooo.....",
        "................",
    ]]

    return parts


EYE_KINDS = [
    "OPEN",
    "WIDE",
    "HALF",
    "CLOSED",
    "HAPPY",
    "LOOK_UP",
    "DETERMINED_L",
    "DETERMINED_R",
    "SAD_L",
    "SAD_R",
]
MOUTH_KINDS = [
    "SMILE",
    "OPEN_SMALL",
    "OPEN_MED",
    "OPEN_BIG",
    "OH",
    "BIG_SMILE",
    "SOFT_SAD",
    "CHEW_1",
    "CHEW_2",
    "FOAM_1",
    "FOAM_2",
    "YAWN",
]


def grid_to_img(grid: list[list[str]], scale: int = 4) -> Image.Image:
    h, w = len(grid), len(grid[0])
    img = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    px = img.load()
    for y in range(h):
        for x in range(w):
            col = PAL.get(grid[y][x])
            if col is not None:
                px[x, y] = col
    return img.resize((w * scale, h * scale), Image.Resampling.NEAREST)


def rgb888_to_rgb565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def export_c_header() -> None:
    keys = list(PAL.keys())
    key_to_idx = {k: i for i, k in enumerate(keys)}
    pal565 = [0 if PAL[k] is None else rgb888_to_rgb565(*PAL[k][:3]) for k in keys]
    alpha = [0 if PAL[k] is None else PAL[k][3] for k in keys]

    parts = make_part_grids()
    lines = [
        "/* Auto-generated by tools/generate_face_assets.py — DO NOT EDIT MANUALLY. */",
        "#pragma once",
        "#include <stdint.h>",
        "",
        f"#define FACE_PALETTE_SIZE {len(keys)}",
        "#define FACE_EYE_W 16",
        "#define FACE_EYE_H 18",
        f"#define FACE_EYE_COUNT {len(EYE_KINDS)}",
        "#define FACE_MOUTH_W 18",
        "#define FACE_MOUTH_H 12",
        f"#define FACE_MOUTH_COUNT {len(MOUTH_KINDS)}",
        "",
        "typedef enum {",
    ]
    for idx, k in enumerate(EYE_KINDS):
        lines.append(f"    FACE_EYE_{k} = {idx},")
    lines.append("} face_eye_t;")
    lines.append("")
    lines.append("typedef enum {")
    for idx, k in enumerate(MOUTH_KINDS):
        lines.append(f"    FACE_MOUTH_{k} = {idx},")
    lines.append("} face_mouth_t;")
    lines.append("")
    lines.append(f"static const uint16_t kFacePal565[{len(keys)}] = {{")
    lines.append("    " + ", ".join(f"0x{v:04X}" for v in pal565))
    lines.append("};")
    lines.append("")
    lines.append(f"static const uint8_t kFaceAlpha[{len(keys)}] = {{")
    lines.append("    " + ", ".join(str(a) for a in alpha))
    lines.append("};")
    lines.append("")

    # Eyes array
    lines.append("static const uint8_t kFaceEyes[FACE_EYE_COUNT][FACE_EYE_W * FACE_EYE_H] = {")
    for k in EYE_KINDS:
        g = make_eye_grid(k)
        lines.append(f"    /* {k} */ {{")
        for row in g:
            lines.append("        " + ",".join(str(key_to_idx[c]) for c in row) + ",")
        lines.append("    },")
    lines.append("};")
    lines.append("")

    # Mouths array
    lines.append("static const uint8_t kFaceMouths[FACE_MOUTH_COUNT][FACE_MOUTH_W * FACE_MOUTH_H] = {")
    for k in MOUTH_KINDS:
        g = make_mouth_grid(k)
        lines.append(f"    /* {k} */ {{")
        for row in g:
            lines.append("        " + ",".join(str(key_to_idx[c]) for c in row) + ",")
        lines.append("    },")
    lines.append("};")
    lines.append("")

    # Individual parts
    for pname, g in parts.items():
        h, w = len(g), len(g[0])
        lines.append(f"#define FACE_PART_{pname}_W {w}")
        lines.append(f"#define FACE_PART_{pname}_H {h}")
        lines.append(f"static const uint8_t kFacePart_{pname}[{w * h}] = {{")
        for row in g:
            lines.append("    " + ",".join(str(key_to_idx[c]) for c in row) + ",")
        lines.append("};")
        lines.append("")

    HEADER_OUT.parent.mkdir(parents=True, exist_ok=True)
    HEADER_OUT.write_text("\n".join(lines), encoding="utf-8")
    print(f"Generated C header: {HEADER_OUT} ({HEADER_OUT.stat().st_size} bytes)")


def load_font(size: int, bold: bool = False) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    candidates = (
        (r"C:\Windows\Fonts\segoeuib.ttf", r"C:\Windows\Fonts\arialbd.ttf")
        if bold
        else (r"C:\Windows\Fonts\segoeui.ttf", r"C:\Windows\Fonts\arial.ttf")
    )
    for c in candidates:
        if Path(c).is_file():
            return ImageFont.truetype(c, size)
    return ImageFont.load_default()


def render_face_frame(
    *,
    eye: str = "OPEN",
    mouth: str = "SMILE",
    fur: tuple[int, int, int, int] = FUR_DAY,
    gaze_x: int = 0,
    gaze_y: int = 0,
    nose_dy: int = 0,
    blush_alpha: float = 0.72,
    ring_color: tuple[int, int, int, int] | None = None,
    ring_deg: int = 0,
    chin_caption: str = "",
    chin_timer: str = "",
    show_wallet: tuple[int, int] | None = None,
    prop: str = "",
    prop_phase: int = 0,
    show_dots: bool = False,
    show_switch_overlay: bool = False,
    safe_r: int = 150,
    show_safe_guide: bool = False,
) -> Image.Image:
    """Render a 1:1 360x360 round bunny face matching firmware/main/ui.cpp."""
    scr = 360
    cx = cy = 180
    img = Image.new("RGBA", (scr, scr), (16, 18, 36, 255))
    draw = ImageDraw.Draw(img)

    # Full round display filled with warm bunny fur color
    draw.ellipse([2, 2, scr - 2, scr - 2], fill=fur)

    # Safe bezel ring guide (optional subtle dashed cue in preview sheet)
    r0 = cx - safe_r
    r1 = cx + safe_r
    if show_safe_guide:
        draw.ellipse([r0, r0, r1, r1], outline=(210, 190, 170, 110), width=1)

    # Progress / pulse arc sitting cleanly inside safe radius
    if ring_color and ring_deg > 0:
        draw.ellipse([r0 + 2, r0 + 2, r1 - 2, r1 - 2], outline=(228, 212, 194, 170), width=7)
        if ring_deg >= 360:
            draw.ellipse([r0 + 2, r0 + 2, r1 - 2, r1 - 2], outline=ring_color, width=7)
        else:
            draw.arc([r0 + 2, r0 + 2, r1 - 2, r1 - 2], start=-90, end=-90 + ring_deg, fill=ring_color, width=7)

    # Subtle connectivity dot inside top safe rim
    draw.ellipse([cx - 4, r0 + 10, cx + 4, r0 + 18], fill=(72, 214, 126, 255))

    parts = make_part_grids()

    def paste_centered(part_img: Image.Image, dx: int, dy: int, alpha_mul: float = 1.0) -> None:
        if alpha_mul < 0.99:
            r, g, b, a = part_img.split()
            a = a.point(lambda v: int(v * alpha_mul))
            part_img = Image.merge("RGBA", (r, g, b, a))
        img.alpha_composite(part_img, (cx + dx - part_img.width // 2, cy + dy - part_img.height // 2))

    # Blush cheeks + tiny whiskers
    blush_img = grid_to_img(parts["BLUSH"], scale=4)
    whisk_img = grid_to_img(parts["WHISKER"], scale=3)
    eye_base_y = -42 if show_switch_overlay else -26
    cheek_y = 10 if show_switch_overlay else 18

    paste_centered(blush_img, -78, cheek_y, blush_alpha)
    paste_centered(blush_img, 78, cheek_y, blush_alpha)
    paste_centered(whisk_img, -108, cheek_y - 2, 0.75)
    paste_centered(whisk_img, 108, cheek_y - 2, 0.75)

    # Eyes (follow gaze_x / gaze_y; supports symmetrical L/R brow variants)
    eye_l = f"{eye}_L" if eye in ("SAD", "DETERMINED") else eye
    eye_r = f"{eye}_R" if eye in ("SAD", "DETERMINED") else eye
    paste_centered(grid_to_img(make_eye_grid(eye_l), scale=4), -56 + gaze_x, eye_base_y + gaze_y)
    paste_centered(grid_to_img(make_eye_grid(eye_r), scale=4), 56 + gaze_x, eye_base_y + gaze_y)

    # Pink twitching nose
    nose_img = grid_to_img(parts["NOSE"], scale=4)
    paste_centered(nose_img, 0, (cheek_y - 14) + nose_dy)

    # Mouth (unless covered by lower-half switch confirm card)
    if not show_switch_overlay:
        mouth_img = grid_to_img(make_mouth_grid(mouth), scale=4)
        paste_centered(mouth_img, 0, 34)

    # State props inside safe radius
    if prop == "ZZZ":
        zzz_img = grid_to_img(parts["ZZZ"], scale=3)
        paste_centered(zzz_img, 78, -78 - (prop_phase % 3) * 4)
    elif prop == "DOTS":
        for i in range(3):
            dy_dot = -4 if (prop_phase % 3) == i else 0
            col = (186, 166, 250, 255) if i != 2 else (255, 180, 123, 255)
            dx_dot = 58 + i * 16
            draw.ellipse([cx + dx_dot - 5, cy - 82 + dy_dot - 5, cx + dx_dot + 5, cy - 82 + dy_dot + 5], fill=col)
    elif prop == "EAT":
        car_img = grid_to_img(parts["CARROT"], scale=3)
        paste_centered(car_img, 42, 62 - (prop_phase % 2) * 5)
    elif prop == "BRUSH":
        br_img = grid_to_img(parts["BRUSH"], scale=3)
        shift = -10 if prop_phase % 2 == 0 else 10
        paste_centered(br_img, 18 + shift, 44)
    elif prop == "SPARKLES":
        sp = grid_to_img(parts["SPARKLE"], scale=3)
        sp_sm = grid_to_img(parts["SPARKLE"], scale=2)
        pts = [(-96, -74), (96, -72), (-106, 62), (104, 58), (0, -104)]
        for idx, (sx, sy) in enumerate(pts):
            paste_centered(sp if (idx + prop_phase) % 2 == 0 else sp_sm, sx, sy)

    f14 = load_font(14, bold=True)
    f15 = load_font(15, bold=True)
    f20 = load_font(20, bold=True)

    # Chin timer (missions)
    if chin_timer:
        bb = draw.textbbox((0, 0), chin_timer, font=f20)
        draw.text((cx - (bb[2] - bb[0]) // 2, cy + 78), chin_timer, fill=(58, 44, 68, 255), font=f20)

    # Chin caption
    if chin_caption:
        bb = draw.textbbox((0, 0), chin_caption, font=f15)
        draw.text((cx - (bb[2] - bb[0]) // 2, cy + 104), chin_caption, fill=(92, 66, 78, 255), font=f15)

    # Minimal wallet at chin (carrot + count, star + count)
    if show_wallet is not None:
        carrots, stars = show_wallet
        ic_c = grid_to_img(parts["CARROT"], scale=2)
        ic_s = grid_to_img(parts["STAR"], scale=2)
        py = cy + (66 if chin_caption else 92)
        draw.rounded_rectangle([cx - 64, py - 2, cx + 64, py + 26], radius=14, fill=(244, 228, 208, 235), outline=(228, 198, 170, 220), width=1)
        img.alpha_composite(ic_c, (cx - 56, py))
        draw.text((cx - 30, py + 4), str(carrots), fill=(62, 44, 58, 255), font=f14)
        img.alpha_composite(ic_s, (cx + 2, py))
        draw.text((cx + 28, py + 4), f"{stars}/5", fill=(166, 114, 22, 255), font=f14)

    # Story-switch confirm lower-half overlay (keeps eyes visible, stays inside R=150!)
    if show_switch_overlay:
        draw.rounded_rectangle([cx - 110, cy + 4, cx + 110, cy + 114], radius=22, fill=(38, 43, 82, 248), outline=(255, 180, 123, 255), width=2)
        m1 = "Đổi truyện tốn 1 cà rốt?"
        b1 = draw.textbbox((0, 0), m1, font=f14)
        draw.text((cx - (b1[2] - b1[0]) // 2, cy + 16), m1, fill=(255, 247, 237, 255), font=f14)
        m2 = "Ví còn: 5 cà rốt"
        b2 = draw.textbbox((0, 0), m2, font=load_font(13, bold=False))
        draw.text((cx - (b2[2] - b2[0]) // 2, cy + 37), m2, fill=(165, 180, 252, 255), font=load_font(13, bold=False))
        draw.rounded_rectangle([cx - 98, cy + 62, cx - 5, cy + 102], radius=19, fill=(255, 180, 123, 255))
        draw.rounded_rectangle([cx + 5, cy + 62, cx + 98, cy + 102], radius=19, fill=(110, 231, 183, 255))
        by = draw.textbbox((0, 0), "Đổi (-1)", font=f14)
        bn = draw.textbbox((0, 0), "Nghe tiếp", font=f14)
        draw.text((cx - 51 - (by[2] - by[0]) // 2, cy + 73), "Đổi (-1)", fill=(26, 29, 58, 255), font=f14)
        draw.text((cx + 51 - (bn[2] - bn[0]) // 2, cy + 73), "Nghe tiếp", fill=(26, 29, 58, 255), font=f14)

    # Small page dots at bottom inside safe radius
    if show_dots:
        dy_dots = cy + safe_r - 18
        draw.rounded_rectangle([cx - 16, dy_dots, cx - 2, dy_dots + 6], radius=3, fill=(217, 107, 56, 255))
        draw.ellipse([cx + 8, dy_dots, cx + 14, dy_dots + 6], fill=(176, 152, 138, 190))

    return img


def render_parent_tile(safe_r: int = 150) -> Image.Image:
    scr = 360
    cx = cy = 180
    img = Image.new("RGBA", (scr, scr), (16, 18, 36, 255))
    draw = ImageDraw.Draw(img)
    draw.ellipse([2, 2, scr - 2, scr - 2], fill=(29, 33, 68, 255))
    r0, r1 = cx - safe_r, cx + safe_r
    draw.ellipse([r0 + 2, r0 + 2, r1 - 2, r1 - 2], outline=(48, 54, 96, 255), width=8)
    draw.arc([r0 + 2, r0 + 2, r1 - 2, r1 - 2], start=-90, end=155, fill=(110, 231, 183, 255), width=10)
    f15 = load_font(15, bold=True)
    f18 = load_font(18, bold=True)
    f13 = load_font(13, bold=True)

    def ctext(t: str, y: int, fnt: ImageFont.ImageFont, col: tuple[int, int, int, int]) -> None:
        bb = draw.textbbox((0, 0), t, font=fnt)
        draw.text((cx - (bb[2] - bb[0]) // 2, y), t, fill=col, font=fnt)

    ctext("Phụ Huynh • Duyệt", cy - 118, f18, (255, 180, 123, 255))
    ctext("Đang giữ xác nhận... 68%", cy - 90, f13, (110, 231, 183, 255))
    ctext("Chờ duyệt: Ăn cơm", cy - 58, f18, (255, 247, 237, 255))
    draw.rounded_rectangle([cx - 114, cy - 22, cx - 6, cy + 26], radius=22, fill=(110, 231, 183, 255))
    draw.rounded_rectangle([cx + 6, cy - 22, cx + 114, cy + 26], radius=22, fill=(252, 165, 165, 255))
    b1 = draw.textbbox((0, 0), "Tốt (+1)", font=f15)
    b2 = draw.textbbox((0, 0), "Chưa tốt", font=f15)
    draw.text((cx - 60 - (b1[2] - b1[0]) // 2, cy - 7), "Tốt (+1)", fill=(26, 29, 58, 255), font=f15)
    draw.text((cx + 60 - (b2[2] - b2[0]) // 2, cy - 7), "Chưa tốt", fill=(26, 29, 58, 255), font=f15)

    for lbl, dx, act in [("Việc", -64, True), ("Ví", 0, False), ("Máy", 64, False)]:
        col = (255, 180, 123, 255) if act else (49, 55, 102, 255)
        tc = (26, 29, 58, 255) if act else (255, 247, 237, 255)
        draw.rounded_rectangle([cx + dx - 28, cy + 64, cx + dx + 28, cy + 96], radius=12, fill=col)
        bb = draw.textbbox((0, 0), lbl, font=f13)
        draw.text((cx + dx - (bb[2] - bb[0]) // 2, cy + 72), lbl, fill=tc, font=f13)

    dy_dots = cy + safe_r - 18
    draw.ellipse([cx - 14, dy_dots, cx - 8, dy_dots + 6], fill=(165, 180, 252, 130))
    draw.rounded_rectangle([cx + 2, dy_dots, cx + 16, dy_dots + 6], radius=3, fill=(255, 180, 123, 255))
    return img


def render_expressions_sheet() -> None:
    specs = [
        ("1. Sáng (Bright Open)", render_face_frame(eye="WIDE", mouth="SMILE", show_wallet=(5, 2), show_dots=True, show_safe_guide=True)),
        ("2. Trưa / Chiều (Calm)", render_face_frame(eye="OPEN", mouth="SMILE", gaze_x=6, show_wallet=(5, 2), show_dots=True, show_safe_guide=True)),
        ("3. Tối (Soft Droopy)", render_face_frame(eye="HALF", mouth="SMILE", fur=FUR_EVENING, show_wallet=(5, 2), show_dots=True, show_safe_guide=True)),
        ("4. Đêm (Ngủ + Zzz)", render_face_frame(eye="CLOSED", mouth="SMILE", fur=FUR_NIGHT, prop="ZZZ", blush_alpha=0.45, show_dots=True, show_safe_guide=True)),
        ("5. Đang nghe (Mic pulse)", render_face_frame(eye="WIDE", mouth="OH", ring_color=(106, 230, 184, 255), ring_deg=230, chin_caption="Thỏ đang nghe...", show_safe_guide=True)),
        ("6. Đang tìm (Look up)", render_face_frame(eye="LOOK_UP", mouth="SMILE", gaze_y=-4, prop="DOTS", prop_phase=1, ring_color=(186, 166, 250, 255), ring_deg=110, chin_caption="Đợi Thỏ xíu...", show_safe_guide=True)),
        ("7. Kể chuyện (Lip-flap)", render_face_frame(eye="OPEN", mouth="OPEN_MED", ring_color=(255, 180, 123, 255), ring_deg=145, chin_caption="Tấm Cám", show_safe_guide=True)),
        ("8. Ăn cơm (Chewing)", render_face_frame(eye="HAPPY", mouth="CHEW_2", prop="EAT", ring_color=(106, 230, 184, 255), ring_deg=290, chin_timer="24:35", show_safe_guide=True)),
        ("9. Đánh răng (Foam)", render_face_frame(eye="HAPPY", mouth="FOAM_1", prop="BRUSH", ring_color=(118, 204, 250, 255), ring_deg=210, chin_timer="01:12", show_safe_guide=True)),
        ("10. Dọn đồ chơi (Determined)", render_face_frame(eye="DETERMINED", mouth="SMILE", ring_color=(255, 180, 123, 255), ring_deg=130, chin_timer="04:20", show_safe_guide=True)),
        ("11. Mừng (Celebration)", render_face_frame(eye="HAPPY", mouth="BIG_SMILE", blush_alpha=1.0, prop="SPARKLES", ring_color=(255, 204, 52, 255), ring_deg=360, chin_caption="Giỏi quá! +2 cà rốt!", show_safe_guide=True)),
        ("12. Động viên (Encourage)", render_face_frame(eye="SAD", mouth="SOFT_SAD", blush_alpha=0.5, ring_color=(249, 168, 212, 255), ring_deg=360, chin_caption="Lần sau mình cố nhé!", show_safe_guide=True)),
        ("13. Hết cà rốt", render_face_frame(eye="SAD", mouth="SOFT_SAD", show_wallet=(0, 3), ring_color=(252, 165, 165, 255), ring_deg=360, chin_caption="Làm nhiệm vụ nha!", show_safe_guide=True)),
        ("14. Xác nhận đổi truyện", render_face_frame(eye="OPEN", mouth="SMILE", gaze_y=4, ring_color=(255, 180, 123, 255), ring_deg=160, show_switch_overlay=True, show_safe_guide=True)),
        ("15. Quẹt trái: Phụ huynh", render_parent_tile()),
    ]

    cols, rows = 5, 3
    tile_w, tile_h = 360, 396
    margin = 20
    header_h = 68
    sheet_w = cols * tile_w + (cols + 1) * margin
    sheet_h = header_h + rows * tile_h + (rows + 1) * margin

    sheet = Image.new("RGBA", (sheet_w, sheet_h), (16, 18, 36, 255))
    draw = ImageDraw.Draw(sheet)
    title_font = load_font(26, bold=True)
    title = "Bé Thỏ Full-Screen Bunny Face — 360×360 Round LCD (Safe Ø300 px, v0.5.0)"
    tb = draw.textbbox((0, 0), title, font=title_font)
    draw.text(((sheet_w - (tb[2] - tb[0])) // 2, 20), title, fill=(255, 180, 123, 255), font=title_font)

    cap_font = load_font(15, bold=True)
    for idx, (label, face_img) in enumerate(specs):
        r, c = divmod(idx, cols)
        x = margin + c * (tile_w + margin)
        y = header_h + margin + r * (tile_h + margin)
        sheet.alpha_composite(face_img, (x, y))
        bb = draw.textbbox((0, 0), label, font=cap_font)
        draw.text((x + (tile_w - (bb[2] - bb[0])) // 2, y + 366), label, fill=(255, 247, 237, 255), font=cap_font)

    out_png = OUT_DIR / "preview_face_expressions.png"
    sheet.convert("RGB").save(out_png)
    print(f"Generated: {out_png}")


def render_anim_gif() -> None:
    """20 fps animated GIF: Idle (blink + glance + nose twitch) -> Talking (lip-flap) -> Celebration."""
    frames: list[Image.Image] = []
    label_font = load_font(16, bold=True)

    def tag_frame(im: Image.Image, text: str) -> Image.Image:
        out = Image.new("RGBA", (360, 392), (16, 18, 36, 255))
        out.alpha_composite(im, (0, 0))
        d = ImageDraw.Draw(out)
        bb = d.textbbox((0, 0), text, font=label_font)
        d.text(((360 - (bb[2] - bb[0])) // 2, 364), text, fill=(255, 180, 123, 255), font=label_font)
        return out.convert("P", palette=Image.Palette.ADAPTIVE, colors=64)

    # 1. Idle (30 frames @ 50ms = 1.5s): glance right, blink, nose twitch
    for i in range(30):
        eye = "OPEN"
        if i in (8, 11):
            eye = "HALF"
        elif i in (9, 10):
            eye = "CLOSED"
        gx = int(10 * math.sin(i / 4.5)) if i >= 14 else 0
        nose_dy = -3 if i in (22, 24) else (1 if i == 23 else 0)
        im = render_face_frame(eye=eye, mouth="SMILE", gaze_x=gx, nose_dy=nose_dy, show_wallet=(5, 2), show_dots=True)
        frames.append(tag_frame(im, "Idle • Chớp mắt, liếc & nhúc nhích mũi"))

    # 2. Talking / Telling story (32 frames @ 50ms = 1.6s): simulated speech PCM envelope lip-flap
    speech_env = [
        0, 20, 55, 80, 45, 15, 65, 90, 70, 25, 0, 0,
        30, 75, 85, 40, 20, 60, 95, 50, 15, 0,
        35, 80, 65, 30, 70, 85, 40, 15, 0, 0,
    ]
    for i, amp in enumerate(speech_env):
        if amp < 12:
            m = "SMILE"
        elif amp < 35:
            m = "OPEN_SMALL"
        elif amp < 68:
            m = "OPEN_MED"
        else:
            m = "OPEN_BIG"
        eye = "HALF" if i in (14, 17) else ("CLOSED" if i in (15, 16) else "OPEN")
        im = render_face_frame(
            eye=eye,
            mouth=m,
            ring_color=(255, 180, 123, 255),
            ring_deg=90 + i * 3,
            chin_caption="Tấm Cám",
        )
        frames.append(tag_frame(im, "Kể chuyện • Nhép miệng theo âm thanh"))

    # 3. Celebration (24 frames @ 50ms = 1.2s): ^ ^ happy eyes, big smile, bright blush, twinkling sparkles
    for i in range(24):
        blush = 0.85 + 0.15 * abs(math.sin(i * 0.5))
        im = render_face_frame(
            eye="HAPPY",
            mouth="BIG_SMILE",
            blush_alpha=blush,
            prop="SPARKLES",
            prop_phase=i // 3,
            ring_color=(255, 204, 52, 255),
            ring_deg=360,
            chin_caption="Giỏi quá! +2 cà rốt!",
        )
        frames.append(tag_frame(im, "Mừng hoàn thành • Pháo hoa & Cười tươi"))

    out_gif = OUT_DIR / "preview_face_anim.gif"
    frames[0].save(
        out_gif,
        save_all=True,
        append_images=frames[1:],
        duration=50,  # 20 fps!
        loop=0,
        optimize=False,
    )
    print(f"Generated: {out_gif} ({len(frames)} frames @ 20 fps)")


def main() -> None:
    export_c_header()
    render_expressions_sheet()
    render_anim_gif()


if __name__ == "__main__":
    main()
