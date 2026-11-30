"""Render v0.6.0 vs v0.6.1 UI preview sheets (PNG) at 360x360 round.

Outputs:
  - tools/preview_ui_v061_before_after.png : 9-row x 3-col comparison:
        Col 1: Before (v0.6.0)
        Col 2: After  (v0.6.1 clean hardware view)
        Col 3: After  (v0.6.1 with touch hit-area boundaries & px/mm)
  - tools/preview_touch_targets.png        : 3x3 clean v0.6.1 showcase

Mirrors the exact layout constants and palette in firmware/main/ui.cpp (v0.6.1).
Usage: python tools/render_touch_targets_preview.py
"""

from __future__ import annotations

import math
from pathlib import Path

from PIL import Image, ImageDraw

from generate_face_assets import (
    FUR_DAY,
    grid_to_img,
    load_font,
    make_eye_grid,
    make_mouth_grid,
    make_part_grids,
)

OUT_DIR = Path(__file__).resolve().parent
OUT_BEFORE_AFTER = OUT_DIR / "preview_ui_v061_before_after.png"
OUT_GRID = OUT_DIR / "preview_touch_targets.png"

SCR = 360
C = SCR // 2
SAFE_R = 150
PX_PER_MM = 360 / 47.0  # 1.85" (47 mm) round panel (~7.66 px/mm)

# ---- v0.6.0 legacy constants (for accurate Before column) ----
OLD_SEG_GAP = 6
OLD_SPLIT_TOP = 22
OLD_BOTTOM_SEG_TOP = 38
OLD_COMPACT_EYE_Y = -36
OLD_TASK_FACE_DY = -24
OLD_PARENT_TAB_TOP = 66

OLD_INK = (62, 44, 58)
OLD_INK_SOFT = (110, 83, 94)
OLD_CREAM = (255, 247, 237)
OLD_PEACH = (255, 180, 123)
OLD_MINT = (110, 231, 183)
OLD_SKY = (125, 211, 252)
OLD_CORAL = (252, 165, 165)
OLD_LAVENDER = (186, 166, 250)
OLD_CARD_SOFT = (49, 55, 102)
OLD_BG_DARK = (26, 29, 58)
OLD_PARENT_BG = (29, 33, 68)
OLD_ORANGE = (217, 107, 56)
OLD_FUR_PILL = (244, 228, 208)
OLD_FUR_BORDER = (228, 198, 170)
OLD_MUTED = (165, 180, 252)

# ---- v0.6.1 soft pastel kawaii palette (exact match to ui.cpp) ----
INK = (74, 53, 72)               # #4A3548 warm cocoa-plum
INK_DARK = (48, 36, 58)          # #30243A deep plum
INK_SOFT = (140, 111, 122)       # #8C6F7A dusty cocoa
CREAM = (255, 246, 232)          # #FFF6E8
CLOUD = (255, 253, 249, 236)     # #FFFDF9 translucent milk white
CLOUD_BORDER = (232, 210, 188)   # #E8D2BC warm sand
CLOUD_SHADOW = (220, 194, 168, 150)

# Pastel plush buttons: (fill, border, bottom_shadow)
BTN_BLUSH = ((255, 214, 227), (245, 180, 201), (224, 150, 174))    # #FFD6E3
BTN_CARROT = ((255, 216, 179), (245, 186, 134), (223, 155, 99))    # #FFD8B3
BTN_MINT = ((197, 242, 220), (150, 224, 188), (111, 196, 155))     # #C5F2DC
BTN_SKY = ((205, 236, 251), (156, 213, 243), (120, 185, 220))      # #CDECFB
BTN_ROSE = ((255, 209, 209), (243, 168, 168), (219, 138, 138))     # #FFD1D1
BTN_LAV = ((226, 217, 253), (198, 183, 245), (166, 148, 223))      # #E2D9FD

RING_PEACH = (245, 186, 134)     # #F5BA86
RING_MINT = (126, 223, 181)      # #7EDFB5
RING_CORAL = (243, 168, 168)     # #F3A8A8
RING_TRACK_LIGHT = (238, 223, 207)

ORANGE_TXT = (217, 107, 56)      # #D96B38

PARENT_BG = (43, 35, 56)         # #2B2338 warm twilight plum
PARENT_RING_TRACK = (62, 51, 82) # #3E3352
PARENT_CARD = (59, 49, 77)       # #3B314D
PARENT_CARD_BORDER = (86, 73, 110)  # #56496E
PARENT_CARD_SHADOW = (31, 25, 42)   # #1F192A
PARENT_MUTED = (200, 185, 220)   # #C8B9DC

PARTS = make_part_grids()
F13 = load_font(13, bold=True)
F15 = load_font(15, bold=True)
F16 = load_font(16, bold=True)
F18 = load_font(18, bold=True)
F20 = load_font(20, bold=True)
F28 = load_font(28, bold=True)


def safe_half(y: float) -> float:
    r2 = SAFE_R * SAFE_R - y * y
    return math.sqrt(r2) if r2 > 0 else 0.0


def visible_size(x0, y0, x1, y1) -> tuple[int, int]:
    xs, ys = [], []
    for y in range(int(y0), int(y1)):
        hw = safe_half(y + 0.5)
        lo, hi = max(x0, -hw), min(x1, hw)
        if hi > lo:
            ys.append(y)
            xs.extend([lo, hi])
    if not ys:
        return 0, 0
    return int(max(xs) - min(xs)), int(ys[-1] - ys[0] + 1)


def dashed_rect(d: ImageDraw.ImageDraw, x0, y0, x1, y1, col, dash=6):
    for x in range(int(x0), int(x1), dash * 2):
        d.line([x, y0, min(x + dash, x1), y0], fill=col, width=2)
        d.line([x, y1, min(x + dash, x1), y1], fill=col, width=2)
    for y in range(int(y0), int(y1), dash * 2):
        d.line([x0, y, x0, min(y + dash, y1)], fill=col, width=2)
        d.line([x1, y, x1, min(y + dash, y1)], fill=col, width=2)


class Panel:
    def __init__(self, bg=FUR_DAY, ring_track=RING_TRACK_LIGHT):
        self.img = Image.new("RGBA", (SCR, SCR), (16, 15, 24, 255))
        self.d = ImageDraw.Draw(self.img)
        self.d.ellipse([0, 0, SCR - 1, SCR - 1], fill=bg)
        self.ring_track = ring_track
        self._ring = None
        self._late_arcs: list = []
        self.targets: list[tuple[tuple[int, int, int, int], str, tuple[int, int, int]]] = []

    def rect(self, x0, y0, x1, y1, fill, radius=0, outline=None, width=1):
        if len(fill) == 4 and fill[3] < 255:
            ov = Image.new("RGBA", (SCR, SCR), (0, 0, 0, 0))
            od = ImageDraw.Draw(ov)
            od.rounded_rectangle(
                [C + x0, C + y0, C + x1 - 1, C + y1 - 1],
                radius=radius, fill=fill, outline=outline, width=width,
            )
            self.img = Image.alpha_composite(self.img, ov)
            self.d = ImageDraw.Draw(self.img)
        else:
            self.d.rounded_rectangle(
                [C + x0, C + y0, C + x1 - 1, C + y1 - 1],
                radius=radius, fill=fill, outline=outline, width=width,
            )

    def plush_btn(self, cx, cy, w, h, style, radius=28, shadow_dy=4):
        fill, border, shadow = style
        x0, y0 = cx - w // 2, cy - h // 2
        x1, y1 = x0 + w, y0 + h
        # Bottom plush tactile shadow
        self.rect(x0, y0 + shadow_dy, x1, y1 + shadow_dy, shadow, radius=radius)
        # Main soft pastel pillow + subtle matching border
        self.rect(x0, y0, x1, y1, fill, radius=radius, outline=border, width=2)

    def cloud_pill(self, cx, cy, w, h, border_col=CLOUD_BORDER, radius=None):
        if radius is None:
            radius = h // 2
        x0, y0 = cx - w // 2, cy - h // 2
        x1, y1 = x0 + w, y0 + h
        self.rect(x0, y0 + 3, x1, y1 + 3, CLOUD_SHADOW, radius=radius)
        self.rect(x0, y0, x1, y1, CLOUD, radius=radius, outline=border_col, width=2)

    def text(self, x, y, s, font, fill):
        bb = self.d.multiline_textbbox((0, 0), s, font=font, align="center", spacing=2)
        w, h = bb[2] - bb[0], bb[3] - bb[1]
        self.d.multiline_text(
            (C + x - w / 2 - bb[0], C + y - h / 2 - bb[1]),
            s, font=font, fill=fill, align="center", spacing=2,
        )

    def text_left(self, x, y, s, font, fill):
        bb = self.d.textbbox((0, 0), s, font=font)
        h = bb[3] - bb[1]
        self.d.text((C + x - bb[0], C + y - h / 2 - bb[1]), s, font=font, fill=fill)

    def paste(self, part: Image.Image, dx, dy, alpha=1.0):
        if alpha < 0.99:
            r, g, b, a = part.split()
            a = a.point(lambda v: int(v * alpha))
            part = Image.merge("RGBA", (r, g, b, a))
        self.img.alpha_composite(part, (C + dx - part.width // 2, C + dy - part.height // 2))
        self.d = ImageDraw.Draw(self.img)

    def ico(self, name: str, dx: int, dy: int, scale: int = 2):
        self.paste(grid_to_img(PARTS[name], scale), dx, dy)

    def ico_text(self, cx: int, cy: int, ico_name: str, s: str, font, fill, scale: int = 2, gap: int = 6):
        im = grid_to_img(PARTS[ico_name], scale)
        bb = self.d.textbbox((0, 0), s, font=font)
        tw, th = bb[2] - bb[0], bb[3] - bb[1]
        total_w = im.width + gap + tw
        x0 = cx - total_w / 2
        self.paste(im, int(round(x0 + im.width / 2)), cy)
        self.d.text((C + x0 + im.width + gap - bb[0], C + cy - th / 2 - bb[1]), s, font=font, fill=fill)

    def face(self, eye="OPEN", mouth="SMILE", dy=0, compact=False, show_mouth=True, gaze_y=0, blush_alpha=0.72):
        eye_y = OLD_COMPACT_EYE_Y if compact else -26 + dy
        cheek = 4 if compact else 18 + dy
        nose = -2 if compact else 4 + dy
        blush = grid_to_img(PARTS["BLUSH"], 4)
        whisk = grid_to_img(PARTS["WHISKER"], 3)
        self.paste(blush, -78, cheek, blush_alpha)
        self.paste(blush, 78, cheek, blush_alpha)
        self.paste(whisk, -108, cheek - 2, 0.7)
        self.paste(whisk, 108, cheek - 2, 0.7)
        el = f"{eye}_L" if eye in ("SAD", "DETERMINED") else eye
        er = f"{eye}_R" if eye in ("SAD", "DETERMINED") else eye
        self.paste(grid_to_img(make_eye_grid(el), 4), -56, eye_y + gaze_y)
        self.paste(grid_to_img(make_eye_grid(er), 4), 56, eye_y + gaze_y)
        self.paste(grid_to_img(PARTS["NOSE"], 4), 0, nose)
        if show_mouth and not compact:
            self.paste(grid_to_img(make_mouth_grid(mouth), 4), 0, 34 + dy)

    def ring(self, color, deg, width=7):
        self._ring = (color, deg, width)

    def status_dot(self, col=(126, 223, 181)):
        r0 = C - SAFE_R
        self.d.ellipse([C - 4, r0 + 10, C + 4, r0 + 18], fill=col)

    def page_dots(self, active_idx=0, dark=False):
        y = C + SAFE_R - 22
        act = (245, 186, 134) if dark else ORANGE_TXT
        dim = (130, 118, 156) if dark else (196, 174, 158)
        if active_idx == 0:
            self.d.rounded_rectangle([C - 14, y, C, y + 6], radius=3, fill=act)
            self.d.ellipse([C + 8, y, C + 14, y + 6], fill=dim)
        else:
            self.d.ellipse([C - 14, y, C - 8, y + 6], fill=dim)
            self.d.rounded_rectangle([C, y, C + 14, y + 6], radius=3, fill=act)

    def target(self, x0, y0, x1, y1, label="", color=(220, 50, 80)):
        self.targets.append(((x0, y0, x1, y1), label, color))

    def finish(self, show_targets=False) -> Image.Image:
        if self._ring:
            color, deg, width = self._ring
            r0, r1 = C - SAFE_R + 2, C + SAFE_R - 2
            self.d.ellipse([r0, r0, r1, r1], outline=self.ring_track, width=width)
            if deg >= 360:
                self.d.ellipse([r0, r0, r1, r1], outline=color, width=width)
            elif deg > 0:
                self.d.arc([r0, r0, r1, r1], start=-90, end=-90 + deg, fill=color, width=width)
        for args, kwargs in self._late_arcs:
            self.d.arc(*args, **kwargs)
        self.status_dot()

        img = self.img
        # Translucent bezel ring representing the 3D-printed bunny shell outside SAFE_R
        shell = Image.new("RGBA", (SCR, SCR), (0, 0, 0, 0))
        sd = ImageDraw.Draw(shell)
        sd.rectangle([0, 0, SCR, SCR], fill=(116, 94, 80, 145))
        sd.ellipse([C - SAFE_R, C - SAFE_R, C + SAFE_R, C + SAFE_R], fill=(0, 0, 0, 0))
        img = Image.alpha_composite(img, shell)
        d = ImageDraw.Draw(img)
        d.ellipse([C - SAFE_R, C - SAFE_R, C + SAFE_R, C + SAFE_R], outline=(95, 76, 66, 185), width=1)

        if show_targets:
            for (x0, y0, x1, y1), label, col in self.targets:
                dashed_rect(d, C + max(x0, -C), C + max(y0, -C), C + min(x1, C) - 1, C + min(y1, C) - 1, col)
                if label:
                    vw, vh = visible_size(x0, y0, x1, y1)
                    tag = f"{label} {vw}x{vh}px"
                    tx = C + (max(x0, -SAFE_R) + min(x1, SAFE_R)) / 2
                    ty = C + y0 - 17 if y0 > -SAFE_R + 28 else C + max(y0, -SAFE_R) + 6
                    bb = d.textbbox((0, 0), tag, font=F13)
                    tw = bb[2] - bb[0]
                    d.rounded_rectangle([tx - tw / 2 - 4, ty - 1, tx + tw / 2 + 4, ty + 15], radius=5, fill=(255, 255, 255, 232))
                    d.text((tx - tw / 2, ty), tag, font=F13, fill=col)

        mask = Image.new("L", (SCR, SCR), 0)
        ImageDraw.Draw(mask).ellipse([0, 0, SCR - 1, SCR - 1], fill=255)
        out = Image.new("RGBA", (SCR, SCR), (0, 0, 0, 0))
        out.paste(img, (0, 0), mask)
        return out


# ---- Legacy vector glyphs for accurate v0.6.0 "Before" renders ----
def old_icon(p: Panel, kind: str, x, y, col, s=1.0):
    d = p.d
    X, Y = C + x, C + y
    if kind == "pause":
        d.rounded_rectangle([X - 10 * s, Y - 12 * s, X - 3 * s, Y + 12 * s], radius=2, fill=col)
        d.rounded_rectangle([X + 3 * s, Y - 12 * s, X + 10 * s, Y + 12 * s], radius=2, fill=col)
    elif kind == "play":
        d.polygon([(X - 8 * s, Y - 12 * s), (X - 8 * s, Y + 12 * s), (X + 12 * s, Y)], fill=col)
    elif kind == "next":
        d.polygon([(X - 12 * s, Y - 11 * s), (X - 12 * s, Y + 11 * s), (X + 4 * s, Y)], fill=col)
        d.rectangle([X + 6 * s, Y - 11 * s, X + 11 * s, Y + 11 * s], fill=col)
    elif kind == "mic":
        d.rounded_rectangle([X - 6 * s, Y - 14 * s, X + 6 * s, Y + 4 * s], radius=6 * s, fill=col)
        d.arc([X - 11 * s, Y - 8 * s, X + 11 * s, Y + 10 * s], start=0, end=180, fill=col, width=3)
        d.line([X, Y + 10 * s, X, Y + 15 * s], fill=col, width=3)
    elif kind == "ok":
        d.line([(X - 12 * s, Y), (X - 3 * s, Y + 9 * s), (X + 13 * s, Y - 9 * s)], fill=col, width=int(5 * s))
    elif kind == "home":
        d.polygon([(X - 14 * s, Y - 1 * s), (X, Y - 14 * s), (X + 14 * s, Y - 1 * s)], fill=col)
        d.rectangle([X - 9 * s, Y - 2 * s, X + 9 * s, Y + 12 * s], fill=col)


def old_seg_pos(top: int, left: bool):
    half = OLD_SEG_GAP // 2
    lcy = (top + SAFE_R) // 2 - 6
    lcx = (int(safe_half(lcy)) + half) // 2 + 4
    return (-lcx if left else lcx), lcy


# ======================== v0.6.0 BEFORE SCREENS ========================
def old_playing_hint() -> Image.Image:
    p = Panel()
    p.ring(OLD_PEACH, 120)
    p.face(show_mouth=False)
    p.rect(-118, 22, 118, 94, OLD_FUR_PILL, radius=26, outline=OLD_FUR_BORDER, width=2)
    p.text(-58, 41, "II Chạm: Dừng", F16, OLD_INK)
    p.text(58, 41, "Giữ: Nói", F16, OLD_INK)
    p.text(-58, 75, "<> Đổi truyện", F16, OLD_INK)
    p.text(58, 75, "^v To / nhỏ", F16, OLD_INK)
    p.text(0, 116, "Cô bé quàng khăn đỏ", F16, OLD_INK_SOFT)
    return p.finish(False)


def old_playing_flash() -> Image.Image:
    p = Panel()
    p.ring(OLD_PEACH, 140)
    p.face(mouth="OPEN_MED")
    p.d.ellipse([C - 58, C - 64, C + 58, C + 52], fill=(62, 44, 58, 210))
    old_icon(p, "pause", 0, -20, OLD_CREAM)
    p.text(0, 22, "Dừng", F16, OLD_CREAM)
    p.text(0, 116, "Cô bé quàng khăn đỏ", F16, OLD_INK_SOFT)
    return p.finish(False)


def old_paused() -> Image.Image:
    p = Panel()
    p.ring(OLD_PEACH, 140)
    p.face(compact=True, gaze_y=5)
    half = OLD_SEG_GAP // 2
    p.rect(-C, OLD_SPLIT_TOP, -half, C, OLD_PEACH, radius=40)
    p.rect(half, OLD_SPLIT_TOP, C, C, OLD_SKY, radius=40)
    lx, ly = old_seg_pos(OLD_SPLIT_TOP, True)
    old_icon(p, "mic", lx, ly - 16, OLD_BG_DARK)
    p.text(lx, ly + 16, "Nói", F20, OLD_BG_DARK)
    rx, ry = old_seg_pos(OLD_SPLIT_TOP, False)
    old_icon(p, "next", rx, ry - 16, OLD_BG_DARK)
    p.text(rx, ry + 16, "Đổi", F20, OLD_BG_DARK)
    p.rect(-84, -125, 84, -87, OLD_INK, radius=19)
    old_icon(p, "play", -58, -106, OLD_CREAM, 0.6)
    p.text(10, -106, "Chạm để nghe", F16, OLD_CREAM)
    return p.finish(False)


def old_switch() -> Image.Image:
    p = Panel()
    p.ring(OLD_PEACH, 200)
    p.face(compact=True, gaze_y=5)
    p.text(0, -(SAFE_R - 42), "Đổi truyện khác?", F20, OLD_INK)
    p.text(0, -(SAFE_R - 66), "Tốn 1 cà rốt • còn 5", F16, OLD_ORANGE)
    half = OLD_SEG_GAP // 2
    p.rect(-C, OLD_SPLIT_TOP, -half, C, OLD_PEACH, radius=40)
    p.rect(half, OLD_SPLIT_TOP, C, C, OLD_MINT, radius=40)
    ly = (OLD_SPLIT_TOP + SAFE_R) // 2 - 12
    lx = -((int(safe_half(ly)) + half) // 2 - 6)
    old_icon(p, "next", lx, ly - 30, OLD_BG_DARK)
    p.text(lx, ly, "Đổi", F20, OLD_BG_DARK)
    p.text(lx - 12, ly + 24, "-1", F20, OLD_BG_DARK)
    p.ico("CARROT", lx + 14, ly + 24, 2)
    rx, ry = -lx, ly
    old_icon(p, "play", rx, ry - 30, OLD_BG_DARK)
    p.text(rx, ry + 12, "Nghe\ntiếp", F20, OLD_BG_DARK)
    return p.finish(False)


def old_task() -> Image.Image:
    p = Panel()
    p.ring(OLD_MINT, 250)
    p.face(eye="HAPPY", mouth="CHEW_1", dy=OLD_TASK_FACE_DY)
    p.ico("CARROT", 58, 16, 3)
    p.text(0, -(SAFE_R - 40), "08:42", F28, OLD_INK)
    p.rect(-C, OLD_BOTTOM_SEG_TOP, C, C, OLD_MINT, radius=36)
    cy = (OLD_BOTTOM_SEG_TOP + SAFE_R) // 2 - 4
    old_icon(p, "ok", 0, cy - 14, OLD_BG_DARK)
    p.text(0, cy + 16, "Xong rồi!", F20, OLD_BG_DARK)
    return p.finish(False)


def old_no_carrots() -> Image.Image:
    p = Panel()
    p.ring(OLD_CORAL, 360)
    p.face(eye="SAD", mouth="SOFT_SAD", dy=OLD_TASK_FACE_DY)
    p.text(0, -(SAFE_R - 42), "Hết cà rốt rồi!", F20, OLD_INK)
    p.rect(-C, OLD_BOTTOM_SEG_TOP, C, C, OLD_PEACH, radius=36)
    cy = (OLD_BOTTOM_SEG_TOP + SAFE_R) // 2 - 4
    old_icon(p, "home", 0, cy - 14, OLD_BG_DARK)
    p.text(0, cy + 16, "Về màn chính", F20, OLD_BG_DARK)
    return p.finish(False)


def old_talk() -> Image.Image:
    p = Panel()
    p.ring(OLD_MINT, 230)
    p.face(eye="WIDE", mouth="OH")
    p.text(0, 106, "Thỏ đang nghe...", F16, OLD_INK_SOFT)
    return p.finish(False)


def _old_parent_frame(p: Panel, tab: int, header: str, hint: str):
    p.ring(OLD_CARD_SOFT, 0)
    p.text(0, -(SAFE_R - 42), header, F16, OLD_PEACH)
    p.text(0, -(SAFE_R - 64), hint, F16, OLD_MUTED)
    tx0 = [-C, -50, 54]
    tx1 = [-54, 50, C]
    ly = OLD_PARENT_TAB_TOP + 30
    side = (int(safe_half(ly)) + 54) // 2 + 2
    tlx = [-side, 0, side]
    for i, name in enumerate(["Việc", "Ví", "Máy"]):
        p.rect(tx0[i], OLD_PARENT_TAB_TOP, tx1[i], C, OLD_PEACH if i == tab else OLD_CARD_SOFT, radius=22)
        p.text(tlx[i], ly, name, F20, OLD_BG_DARK if i == tab else OLD_CREAM)


def old_parent_tasks() -> Image.Image:
    p = Panel(bg=OLD_PARENT_BG, ring_track=(48, 54, 96))
    _old_parent_frame(p, 0, "Phụ Huynh • Nhiệm Vụ", "Quẹt phải để về Bé Thỏ")
    names = ["Ăn cơm", "Đánh răng", "Dọn đồ chơi", "Đi ngủ"]
    cols = [OLD_PEACH, OLD_SKY, OLD_MINT, OLD_LAVENDER]
    pos = [(-63, -42), (63, -42), (-63, 22), (63, 22)]
    for i in range(4):
        cx, cy = pos[i]
        p.rect(cx - 61, cy - 29, cx + 61, cy + 29, cols[i], radius=18)
        p.text(cx, cy, names[i], F16, OLD_BG_DARK)
    return p.finish(False)


def old_parent_approve() -> Image.Image:
    p = Panel(bg=OLD_PARENT_BG, ring_track=(48, 54, 96))
    _old_parent_frame(p, 0, "Phụ Huynh • Nhiệm Vụ", "Giữ 1.5s xác nhận • Quẹt phải")
    r0, r1 = C - SAFE_R + 2, C + SAFE_R - 2
    p._late_arcs.append((([r0, r0, r1, r1],), dict(start=-90, end=-90 + 150, fill=OLD_MINT, width=12)))
    p.text(0, -62, "Chờ duyệt: Đánh răng", F20, OLD_CREAM)
    p.rect(-124, -38, -2, 26, OLD_MINT, radius=22)
    p.text(-63, -6, "Tốt (+1)", F20, OLD_BG_DARK)
    p.rect(2, -38, 124, 26, OLD_CORAL, radius=22)
    p.text(63, -6, "Chưa tốt", F20, OLD_BG_DARK)
    p.rect(-75, 27, 75, 65, OLD_CARD_SOFT, radius=19)
    p.text(0, 46, "Bỏ qua", F16, OLD_CREAM)
    return p.finish(False)


# ======================== v0.6.1 AFTER SCREENS ========================
def new_playing_hint(show_targets=False) -> Image.Image:
    p = Panel()
    p.ring(RING_PEACH, 125)
    # Full face stays completely visible! Shifted gently up by -16
    p.face(mouth="OPEN_SMALL", dy=-16)
    # Translucent creamy cloud pill cleanly below mouth (y=+48..+110)
    p.cloud_pill(0, 79, 204, 62, border_col=CLOUD_BORDER, radius=26)
    # Symmetrical 2x2 grid (icon + 1 word)
    p.ico("ICO_PAUSE", -68, 65, 2)
    p.text_left(-50, 65, "Dừng", F16, INK)
    p.ico("ICO_MIC", 20, 65, 2)
    p.text_left(38, 65, "Nói", F16, INK)
    p.ico("ICO_ARROWS_LR", -68, 93, 2)
    p.text_left(-50, 93, "Đổi", F16, INK)
    p.ico("ICO_ARROWS_UD", 20, 93, 2)
    p.text_left(38, 93, "Loa", F16, INK)
    p.target(-C, -C, C, C, "CẢ MẶT", (34, 150, 88))
    return p.finish(show_targets)


def new_playing_flash(show_targets=False) -> Image.Image:
    p = Panel()
    p.ring(RING_PEACH, 145)
    # Bunny face completely unobstructed!
    p.face(mouth="OPEN_MED", dy=0)
    # Cute compact speech bubble near mouth/chin (y=+64..+110)
    p.cloud_pill(0, 87, 134, 44, border_col=BTN_CARROT[1], radius=22)
    p.ico_text(0, 87, "ICO_PAUSE", "Dừng", F18, INK, gap=7)
    p.target(-C, -C, C, C, "CẢ MẶT", (34, 150, 88))
    return p.finish(show_targets)


def new_paused(show_targets=False) -> Image.Image:
    p = Panel()
    p.ring(RING_PEACH, 145)
    # Full smiling bunny face visible above the two plush bean buttons!
    p.face(eye="OPEN", mouth="SMILE", dy=-28, gaze_y=4)
    # Soft floating creamy-mint resume hint at top
    p.cloud_pill(0, -108, 148, 34, border_col=BTN_MINT[1], radius=17)
    p.ico_text(0, -108, "ICO_PLAY", "Chạm nghe", F16, INK, gap=5)
    # Two soft pastel bean buttons (112x64, radius 28) cleanly inside the ring
    p.plush_btn(-61, 62, 112, 64, BTN_BLUSH, radius=28)
    p.ico("ICO_MIC", -61, 50, 2)
    p.text(-61, 76, "Nói", F18, INK_DARK)

    p.plush_btn(61, 62, 112, 64, BTN_CARROT, radius=28)
    p.ico("ICO_NEXT", 61, 50, 2)
    p.text(61, 76, "Đổi", F18, INK_DARK)

    p.text(0, 114, "Quẹt xuống để về", F15, INK_SOFT)

    p.target(-C, -C, C, 26, "NGHE TIẾP", (34, 150, 88))
    p.target(-C, 26, -2, C, "NÓI", (220, 60, 100))
    p.target(2, 26, C, C, "ĐỔI", (210, 105, 30))
    return p.finish(show_targets)


def new_switch(show_targets=False) -> Image.Image:
    p = Panel()
    p.ring(RING_PEACH, 200)
    # Full smiling face visible between header and bean buttons!
    p.face(eye="OPEN", mouth="SMILE", dy=-20, gaze_y=4)
    # Clean concise top prompt inside safe circle
    p.text(0, -114, "Đổi truyện?", F18, INK)
    p.ico_text(0, -90, "CARROT", "Còn 5", F16, ORANGE_TXT, gap=5)
    # Left: Carrot Apricot bean (Đổi -1 carrot)
    p.plush_btn(-61, 68, 112, 64, BTN_CARROT, radius=28)
    p.ico("ICO_NEXT", -84, 55, 2)
    p.text(-60, 55, "-1", F18, ORANGE_TXT)
    p.ico("CARROT", -37, 55, 2)
    p.text(-61, 82, "Đổi", F18, INK_DARK)
    # Right: Fresh Mint bean (Nghe tiếp)
    p.plush_btn(61, 68, 112, 64, BTN_MINT, radius=28)
    p.ico("ICO_PLAY", 61, 55, 2)
    p.text(61, 82, "Nghe tiếp", F16, INK_DARK)

    p.target(-C, 26, -2, C, "ĐỔI", (210, 105, 30))
    p.target(2, 26, C, C, "NGHE TIẾP", (34, 150, 88))
    return p.finish(show_targets)


def new_task(show_targets=False) -> Image.Image:
    p = Panel()
    p.ring(RING_MINT, 255)
    p.face(eye="HAPPY", mouth="CHEW_1", dy=-24)
    p.ico("CARROT", 60, 10, 3)
    # Crisp countdown at top
    p.text(0, -104, "08:42", F28, INK)
    # One big plush Mint pill (196x62 -> >=140px visible!)
    p.plush_btn(0, 74, 196, 62, BTN_MINT, radius=31)
    p.ico_text(0, 74, "ICO_CHECK", "Xong rồi!", F20, INK_DARK, gap=8)
    p.target(-C, 34, C, C, "XONG RỒI", (34, 150, 88))
    return p.finish(show_targets)


def new_no_carrots(show_targets=False) -> Image.Image:
    p = Panel()
    p.ring(RING_CORAL, 360)
    p.face(eye="SAD", mouth="SOFT_SAD", dy=-24, blush_alpha=0.55)
    p.text(0, -104, "Hết cà rốt!", F20, INK)
    # One big plush Carrot Apricot pill (196x62 -> >=140px visible!)
    p.plush_btn(0, 74, 196, 62, BTN_CARROT, radius=31)
    p.ico_text(0, 74, "ICO_HOME", "Về nhà", F20, INK_DARK, gap=8)
    p.target(-C, 34, C, C, "VỀ NHÀ", (210, 105, 30))
    p.target(-C, -C, C, 34, "CẢ MẶT CŨNG VỀ", (34, 150, 88))
    return p.finish(show_targets)


def new_talk(show_targets=False) -> Image.Image:
    p = Panel()
    p.ring(RING_MINT, 240)
    p.face(eye="WIDE", mouth="OH", dy=-8, blush_alpha=0.82)
    p.cloud_pill(0, 88, 164, 44, border_col=BTN_MINT[1], radius=22)
    p.ico_text(0, 88, "ICO_MIC", "Bé nói đi!", F18, INK, gap=7)
    p.target(-C, -C, C, C, "CHẠM DỪNG", (34, 150, 88))
    return p.finish(show_targets)


def _new_parent_chrome(p: Panel, tab: int, header: str, hint: str, hint_col=PARENT_MUTED):
    p.ring(PARENT_RING_TRACK, 0, width=8)
    p.text(0, -108, header, F16, BTN_CARROT[0])
    p.text(0, -86, hint, F15, hint_col)
    # Floating segmented pill dock cleanly inside the safe circle (zero clipping!)
    dock_y = 86
    p.rect(-97, dock_y - 21 + 3, 97, dock_y + 21 + 3, PARENT_CARD_SHADOW, radius=21)
    p.rect(-97, dock_y - 21, 97, dock_y + 21, PARENT_CARD, radius=21, outline=PARENT_CARD_BORDER, width=2)
    tab_xs = [-62, 0, 62]
    for i, name in enumerate(["Việc", "Ví", "Máy"]):
        tx = tab_xs[i]
        if i == tab:
            p.rect(tx - 30, dock_y - 16, tx + 30, dock_y + 16, BTN_CARROT[0], radius=16)
            p.text(tx, dock_y, name, F16, INK_DARK)
        else:
            p.text(tx, dock_y, name, F16, CREAM)
    p.page_dots(active_idx=1, dark=True)
    # Generous bottom hit zones reaching the edge
    p.target(-C, 60, -33, C, "", (130, 170, 255))
    p.target(-31, 60, 31, C, "", (130, 170, 255))
    p.target(33, 60, C, C, "", (130, 170, 255))


def new_parent_tasks(show_targets=False) -> Image.Image:
    p = Panel(bg=PARENT_BG, ring_track=PARENT_RING_TRACK)
    _new_parent_chrome(p, 0, "Phụ huynh • Việc", "Quẹt phải để về")
    items = [
        (-61, -34, BTN_CARROT, "Ăn cơm"),
        (61, -34, BTN_SKY, "Đánh răng"),
        (-61, 26, BTN_MINT, "Dọn đồ chơi"),
        (61, 26, BTN_LAV, "Đi ngủ"),
    ]
    for cx, cy, style, lbl in items:
        p.plush_btn(cx, cy, 114, 50, style, radius=20, shadow_dy=3)
        p.text(cx, cy, lbl, F16, INK_DARK)
        p.target(cx - 61, cy - 29, cx + 61, cy + 29, "", (245, 180, 120))
    return p.finish(show_targets)


def new_parent_approve(show_targets=False) -> Image.Image:
    p = Panel(bg=PARENT_BG, ring_track=PARENT_RING_TRACK)
    _new_parent_chrome(p, 0, "Phụ huynh • Duyệt", "Đang giữ... 68%", hint_col=BTN_MINT[0])
    # 1.5s hold ring sweeps cleanly around safe rim without touching any text!
    r0, r1 = C - SAFE_R + 2, C + SAFE_R - 2
    p._late_arcs.append((([r0, r0, r1, r1],), dict(start=-90, end=-90 + 245, fill=BTN_MINT[0], width=10)))
    p.text(0, -56, "Đánh răng", F20, CREAM)

    p.plush_btn(-62, -8, 114, 56, BTN_MINT, radius=24, shadow_dy=4)
    p.ico_text(-62, -8, "ICO_CHECK", "Tốt +1", F16, INK_DARK, gap=5)

    p.plush_btn(62, -8, 114, 56, BTN_ROSE, radius=24, shadow_dy=4)
    p.text(62, -8, "Chưa tốt", F16, INK_DARK)

    # Secondary soft pill "Bỏ qua"
    p.rect(-58, 28, 58, 58, PARENT_CARD, radius=15, outline=PARENT_CARD_BORDER, width=1)
    p.text(0, 43, "Bỏ qua", F15, CREAM)

    p.target(-124, -42, -2, 24, "GIỮ", (111, 224, 170))
    p.target(2, -42, 124, 24, "GIỮ", (245, 145, 145))
    return p.finish(show_targets)


def build_before_after_sheet() -> None:
    rows_spec = [
        ("1. Đang kể + Gợi ý", "Mặt Thỏ luôn hiện • icon pixel gọn nhẹ", old_playing_hint(), new_playing_hint(False), new_playing_hint(True)),
        ("2. Phản hồi chạm mặt", "Bong bóng nhỏ gần miệng, không che mắt", old_playing_flash(), new_playing_flash(False), new_playing_flash(True)),
        ("3. Tạm dừng truyện", "2 nút bo mềm pastel • mặt Thỏ vẫn cười", old_paused(), new_paused(False), new_paused(True)),
        ("4. Xác nhận đổi truyện", "Nút Đổi (-1 cà rốt) & Nghe tiếp đồng bộ", old_switch(), new_switch(False), new_switch(True)),
        ("5. Nhiệm vụ: Xong rồi!", "Nút mint bo tròn 196px • vùng chạm 292px", old_task(), new_task(False), new_task(True)),
        ("6. Hết cà rốt", "Icon ngôi nhà pixel • nút 196px + chạm mặt", old_no_carrots(), new_no_carrots(False), new_no_carrots(True)),
        ("7. Đang nghe (Nói)", "Bong bóng mic hồng đồng nhất hệ thiết kế", old_talk(), new_talk(False), new_talk(True)),
        ("8. Phụ huynh: Việc", "Nền tím ấm • thanh tab nổi không bị cắt vỏ", old_parent_tasks(), new_parent_tasks(False), new_parent_tasks(True)),
        ("9. Phụ huynh: Duyệt", "Vòng giữ 1.5s thoáng sạch, không đè chữ", old_parent_approve(), new_parent_approve(False), new_parent_approve(True)),
    ]

    pad_x = 26
    col_gap = 24
    row_h = 418
    header_h = 104
    sheet_w = pad_x * 2 + SCR * 3 + col_gap * 2
    sheet_h = header_h + len(rows_spec) * row_h + 24

    sheet = Image.new("RGBA", (sheet_w, sheet_h), (20, 18, 30, 255))
    d = ImageDraw.Draw(sheet)

    d.text((pad_x, 18), "Bé Thỏ UI Redesign — So sánh TRƯỚC (v0.6.0) và SAU (v0.6.1)", font=load_font(26, bold=True), fill=CREAM)
    d.text((pad_x, 52), "360×360 round LCD • Safe Ø300 px (vòng mờ ngoài = vỏ thỏ 3D) • Giữ nguyên tương tác chạm cả mặt & vùng chạm lớn",
           font=load_font(15), fill=PARENT_MUTED)

    col_titles = [
        ("TRƯỚC — v0.6.0", (243, 168, 168)),
        ("SAU — v0.6.1 (Giao diện thật)", (197, 242, 220)),
        ("SAU — v0.6.1 (Vùng chạm ext_click_area)", (255, 216, 179)),
    ]
    for ci, (ctitle, ccol) in enumerate(col_titles):
        cx = pad_x + ci * (SCR + col_gap) + SCR // 2
        bb = d.textbbox((0, 0), ctitle, font=F18)
        d.text((cx - (bb[2] - bb[0]) // 2, 78), ctitle, font=F18, fill=ccol)

    for ri, (title, subtitle, im_old, im_new, im_hit) in enumerate(rows_spec):
        y0 = header_h + ri * row_h
        # Subtle alternating row band
        if ri % 2 == 1:
            d.rounded_rectangle([12, y0 - 4, sheet_w - 12, y0 + row_h - 10], radius=18, fill=(28, 25, 42, 255))
        d.text((pad_x, y0 + 6), title, font=F18, fill=BTN_CARROT[0])
        d.text((pad_x + 270, y0 + 8), subtitle, font=F15, fill=PARENT_MUTED)
        for ci, im in enumerate((im_old, im_new, im_hit)):
            x = pad_x + ci * (SCR + col_gap)
            sheet.alpha_composite(im, (x, y0 + 36))

    sheet.convert("RGB").save(OUT_BEFORE_AFTER)
    print(f"wrote {OUT_BEFORE_AFTER} ({sheet_w}x{sheet_h})")


def build_clean_grid() -> None:
    screens = [
        (new_playing_hint(False), "Đang kể + gợi ý (5 lần đầu)", "chạm=dừng • giữ=nói • quẹt"),
        (new_playing_flash(False), "Chạm mặt → phản hồi nhỏ", "bong bóng gần miệng, không che mặt"),
        (new_paused(False), "Tạm dừng: Nói | Đổi", "chạm mặt trên = nghe tiếp"),
        (new_switch(False), "Xác nhận đổi truyện", "Đổi (-1 cà rốt) • Nghe tiếp"),
        (new_task(False), "Nhiệm vụ: Xong rồi!", "nút mint 196px (vùng chạm 292px)"),
        (new_no_carrots(False), "Hết cà rốt", "Về nhà 196px (cả mặt cũng về)"),
        (new_talk(False), "Đang nghe (Bé nói đi!)", "vòng sáng nhịp mic • chạm để dừng"),
        (new_parent_tasks(False), "Phụ huynh: Việc", "nền tím ấm • tab nổi trong vòng an toàn"),
        (new_parent_approve(False), "Phụ huynh: Duyệt", "giữ 1.5s • vòng sáng thoáng sạch"),
    ]
    cols = 3
    tile_w, tile_h = 400, 444
    rows = (len(screens) + cols - 1) // cols
    sheet = Image.new("RGBA", (cols * tile_w, rows * tile_h + 76), (20, 18, 30, 255))
    d = ImageDraw.Draw(sheet)
    d.text((24, 18), "Bé Thỏ v0.6.1 — Giao diện pastel đồng bộ, mặt Thỏ luôn rõ, vùng chạm lớn",
           font=load_font(22, bold=True), fill=CREAM)
    for i, (img, t1, t2) in enumerate(screens):
        x = (i % cols) * tile_w + 20
        y = (i // cols) * tile_h + 72
        sheet.alpha_composite(img, (x, y))
        d.text((x, y + 368), t1, font=load_font(18, bold=True), fill=BTN_CARROT[0])
        d.text((x, y + 394), t2, font=load_font(15), fill=PARENT_MUTED)
    sheet.convert("RGB").save(OUT_GRID)
    print(f"wrote {OUT_GRID}")


def main() -> None:
    build_before_after_sheet()
    build_clean_grid()


if __name__ == "__main__":
    main()
