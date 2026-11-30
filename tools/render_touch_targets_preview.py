"""Render v0.6 big-touch-target UI previews (PNG) with touch-target outlines.

Mirrors the layout constants in firmware/main/ui.cpp (kSplitTop, kBottomSegTop, kCompactEyeY,
kTaskFaceDy, kParentTabTop, ...). Each panel shows the 360x360 round panel, the shell's safe
circle (CONFIG_STORY_PAL_FACE_SAFE_RADIUS, default 150 px), the widgets, and a dashed outline
of every touch target with its visible size in px and mm (panel ~7.3 px/mm: 47 mm / 360 px...
1.85" round, 360 px -> 0.13 mm/px).

Usage: python tools/render_touch_targets_preview.py  -> tools/preview_touch_targets.png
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

OUT = Path(__file__).resolve().parent / "preview_touch_targets.png"

SCR = 360
C = SCR // 2
SAFE_R = 150
PX_PER_MM = 360 / 47.0  # 1.85" (47 mm) diagonal round panel

# ui.cpp constants
SEG_GAP = 6
SPLIT_TOP = 22
BOTTOM_SEG_TOP = 38
COMPACT_EYE_Y = -36
TASK_FACE_DY = -24
PARENT_TAB_TOP = 66

INK = (62, 44, 58)
INK_SOFT = (110, 83, 94)
CREAM = (255, 247, 237)
PEACH = (255, 180, 123)
MINT = (110, 231, 183)
SKY = (125, 211, 252)
CORAL = (252, 165, 165)
LAVENDER = (186, 166, 250)
CARD_SOFT = (49, 55, 102)
BG_DARK = (26, 29, 58)
PARENT_BG = (29, 33, 68)
ORANGE = (217, 107, 56)
FUR_PILL = (244, 228, 208)
FUR_BORDER = (228, 198, 170)
MUTED = (165, 180, 252)

PARTS = make_part_grids()
F16 = load_font(16, bold=True)
F20 = load_font(20, bold=True)
F28 = load_font(28, bold=True)
F13 = load_font(13, bold=True)


def safe_half(y: float) -> float:
    r2 = SAFE_R * SAFE_R - y * y
    return math.sqrt(r2) if r2 > 0 else 0.0


class Panel:
    def __init__(self, bg=FUR_DAY):
        self.img = Image.new("RGBA", (SCR, SCR), (10, 10, 16, 255))
        self.d = ImageDraw.Draw(self.img)
        self.d.ellipse([0, 0, SCR - 1, SCR - 1], fill=bg)
        self.targets: list[tuple[tuple[int, int, int, int], str, tuple[int, int, int]]] = []

    # coords are centre-relative
    def rect(self, x0, y0, x1, y1, fill, radius=0, outline=None, width=1):
        self.d.rounded_rectangle([C + x0, C + y0, C + x1 - 1, C + y1 - 1], radius=radius, fill=fill,
                                 outline=outline, width=width)

    def text(self, x, y, s, font, fill):
        bb = self.d.multiline_textbbox((0, 0), s, font=font, align="center", spacing=2)
        w, h = bb[2] - bb[0], bb[3] - bb[1]
        self.d.multiline_text((C + x - w / 2 - bb[0], C + y - h / 2 - bb[1]), s, font=font, fill=fill,
                              align="center", spacing=2)

    def paste(self, part: Image.Image, dx, dy, alpha=1.0):
        if alpha < 0.99:
            r, g, b, a = part.split()
            a = a.point(lambda v: int(v * alpha))
            part = Image.merge("RGBA", (r, g, b, a))
        self.img.alpha_composite(part, (C + dx - part.width // 2, C + dy - part.height // 2))

    def face(self, eye="OPEN", mouth="SMILE", dy=0, compact=False, show_mouth=True, gaze_y=0):
        eye_y = COMPACT_EYE_Y if compact else -26 + dy
        cheek = 4 if compact else 18 + dy
        nose = -2 if compact else 4 + dy
        blush = grid_to_img(PARTS["BLUSH"], 4)
        whisk = grid_to_img(PARTS["WHISKER"], 3)
        self.paste(blush, -78, cheek, 0.72)
        self.paste(blush, 78, cheek, 0.72)
        self.paste(whisk, -108, cheek - 2, 0.7)
        self.paste(whisk, 108, cheek - 2, 0.7)
        el = f"{eye}_L" if eye in ("SAD", "DETERMINED") else eye
        er = f"{eye}_R" if eye in ("SAD", "DETERMINED") else eye
        self.paste(grid_to_img(make_eye_grid(el), 4), -56, eye_y + gaze_y)
        self.paste(grid_to_img(make_eye_grid(er), 4), 56, eye_y + gaze_y)
        self.paste(grid_to_img(PARTS["NOSE"], 4), 0, nose)
        if show_mouth and not compact:
            self.paste(grid_to_img(make_mouth_grid(mouth), 4), 0, 34 + dy)

    def ring(self, color, deg):
        self._ring = (color, deg)

    def _draw_ring(self, color, deg):
        r0, r1 = C - SAFE_R + 2, C + SAFE_R - 2
        self.d.ellipse([r0, r0, r1, r1], outline=(232, 216, 198), width=7)
        if deg >= 360:
            self.d.ellipse([r0, r0, r1, r1], outline=color, width=7)
        elif deg > 0:
            self.d.arc([r0, r0, r1, r1], start=-90, end=-90 + deg, fill=color, width=7)

    def target(self, x0, y0, x1, y1, label="", color=(230, 40, 60)):
        self.targets.append(((x0, y0, x1, y1), label, color))

    def finish(self, show_targets=True) -> Image.Image:
        if getattr(self, "_ring", None):
            self._draw_ring(*self._ring)  # firmware keeps the ring above segments
        for args in getattr(self, "_late_arcs", []):
            self.d.arc(*args[0], **args[1])
        img = self.img
        # shell: everything outside the safe circle is hidden by the 3D-printed face
        shell = Image.new("RGBA", (SCR, SCR), (0, 0, 0, 0))
        sd = ImageDraw.Draw(shell)
        sd.rectangle([0, 0, SCR, SCR], fill=(120, 96, 80, 150))
        sd.ellipse([C - SAFE_R, C - SAFE_R, C + SAFE_R, C + SAFE_R], fill=(0, 0, 0, 0))
        img = Image.alpha_composite(img, shell)
        d = ImageDraw.Draw(img)
        d.ellipse([C - SAFE_R, C - SAFE_R, C + SAFE_R, C + SAFE_R], outline=(90, 70, 60, 200), width=1)
        if show_targets:
            for (x0, y0, x1, y1), label, col in self.targets:
                dashed_rect(d, C + max(x0, -C), C + max(y0, -C), C + min(x1, C) - 1, C + min(y1, C) - 1, col)
                if label:
                    vw, vh = visible_size(x0, y0, x1, y1)
                    tag = f"{label} {vw}x{vh}px ({vw / PX_PER_MM:.0f}x{vh / PX_PER_MM:.0f}mm)"
                    tx = C + (max(x0, -C) + min(x1, C)) / 2
                    ty = C + y0 - 19 if y0 > -C + 30 else C + max(y0, -C) + 4  # tag sits above the edge
                    bb = d.textbbox((0, 0), tag, font=F13)
                    w = bb[2] - bb[0]
                    d.rectangle([tx - w / 2 - 3, ty, tx + w / 2 + 3, ty + 16], fill=(255, 255, 255, 220))
                    d.text((tx - w / 2, ty), tag, font=F13, fill=col)
        # round panel mask
        mask = Image.new("L", (SCR, SCR), 0)
        ImageDraw.Draw(mask).ellipse([0, 0, SCR - 1, SCR - 1], fill=255)
        out = Image.new("RGBA", (SCR, SCR), (0, 0, 0, 0))
        out.paste(img, (0, 0), mask)
        return out


def visible_size(x0, y0, x1, y1) -> tuple[int, int]:
    """Bounding box of (rect ∩ safe circle), i.e. what the child can see/touch for sure."""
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


def dashed_rect(d: ImageDraw.ImageDraw, x0, y0, x1, y1, col, dash=7):
    for x in range(int(x0), int(x1), dash * 2):
        d.line([x, y0, min(x + dash, x1), y0], fill=col, width=3)
        d.line([x, y1, min(x + dash, x1), y1], fill=col, width=3)
    for y in range(int(y0), int(y1), dash * 2):
        d.line([x0, y, x0, min(y + dash, y1)], fill=col, width=3)
        d.line([x1, y, x1, min(y + dash, y1)], fill=col, width=3)


# --- simple vector icons standing in for LV_SYMBOL_* glyphs ---------------------------------
def icon(p: Panel, kind: str, x, y, col, s=1.0):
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
    elif kind == "vol":
        d.polygon([(X - 12 * s, Y - 5 * s), (X - 5 * s, Y - 5 * s), (X + 3 * s, Y - 12 * s), (X + 3 * s, Y + 12 * s),
                   (X - 5 * s, Y + 5 * s), (X - 12 * s, Y + 5 * s)], fill=col)
        d.arc([X - 2 * s, Y - 9 * s, X + 12 * s, Y + 9 * s], start=-60, end=60, fill=col, width=3)


def seg_label_pos(top: int, left: bool):
    half = SEG_GAP // 2
    lcy = (top + SAFE_R) // 2 - 6
    lcx = (int(safe_half(lcy)) + half) // 2 + 4
    return (-lcx if left else lcx), lcy


# --- screens ---------------------------------------------------------------------------------
def screen_playing_old() -> Image.Image:
    p = Panel()
    p.ring(PEACH, 120)
    p.face()
    # old v0.5 chin play bar: 34/38/42/38/34 px circles in a 214 px row at y=+96
    xs = [(-107, 34), (-67, 38), (0, 42), (67, 38), (107, 34)]
    for i, (cx, sz) in enumerate(xs):
        x = cx if i == 2 else (cx + (sz // 2 if cx < 0 else -sz // 2))
        p.d.ellipse([C + x - sz / 2, C + 96 - sz / 2, C + x + sz / 2, C + 96 + sz / 2], fill=PEACH if i == 2 else FUR_PILL)
        p.target(x - sz // 2, 96 - sz // 2, x + sz // 2, 96 + sz // 2, "", (230, 40, 60))
    p.text(0, 130, "5 nút 34-42 px (4.4-5.5 mm)", F13, (200, 30, 50))
    return p.finish()


def screen_playing_hint() -> Image.Image:
    p = Panel()
    p.ring(PEACH, 120)
    p.face(show_mouth=False)
    p.rect(-118, 22, 118, 94, FUR_PILL, radius=26, outline=FUR_BORDER, width=2)
    p.text(-58, 41, "II Chạm: Dừng", F16, INK)
    p.text(58, 41, "Giữ: Nói", F16, INK)
    p.text(-58, 75, "<> Đổi truyện", F16, INK)
    p.text(58, 75, "^v To / nhỏ", F16, INK)
    p.text(0, 116, "Cô bé quàng khăn đỏ", F16, INK_SOFT)
    p.target(-C, -C, C, C, "CẢ MẶT", (20, 140, 60))
    return p.finish()


def screen_playing_flash() -> Image.Image:
    p = Panel()
    p.ring(PEACH, 140)
    p.face(mouth="OPEN_MED")
    p.d.ellipse([C - 58, C - 64, C + 58, C + 52], fill=(62, 44, 58, 205))
    icon(p, "pause", 0, -20, CREAM)
    p.text(0, 22, "Dừng", F16, CREAM)
    p.text(0, 116, "Cô bé quàng khăn đỏ", F16, INK_SOFT)
    p.target(-C, -C, C, C, "", (20, 140, 60))
    img = p.finish()
    d = ImageDraw.Draw(img)
    a = (20, 120, 50)
    for sx in (-1, 1):  # horizontal swipe arrows = previous / next story
        x0, x1 = C + sx * 100, C + sx * 140
        d.line([x0, C - 6, x1, C - 6], fill=a, width=5)
        d.polygon([(x1 + sx * 8, C - 6), (x1 - sx * 4, C - 16), (x1 - sx * 4, C + 4)], fill=a)
    for sy in (-1, 1):  # vertical swipe arrows = volume
        y0, y1 = C + sy * 92, C + sy * 128
        d.line([C + 120, y0, C + 120, y1], fill=a, width=5)
        d.polygon([(C + 120, y1 + sy * 8), (C + 110, y1 - sy * 4), (C + 130, y1 - sy * 4)], fill=a)
    return img


def screen_paused() -> Image.Image:
    p = Panel()
    p.ring(PEACH, 140)
    p.face(compact=True, gaze_y=5)
    half = SEG_GAP // 2
    p.rect(-C, SPLIT_TOP, -half, C, PEACH, radius=40)
    p.rect(half, SPLIT_TOP, C, C, SKY, radius=40)
    lx, ly = seg_label_pos(SPLIT_TOP, True)
    icon(p, "mic", lx, ly - 16, BG_DARK)
    p.text(lx, ly + 16, "Nói", F20, BG_DARK)
    rx, ry = seg_label_pos(SPLIT_TOP, False)
    icon(p, "next", rx, ry - 16, BG_DARK)
    p.text(rx, ry + 16, "Đổi", F20, BG_DARK)
    p.rect(-84, -125, 84, -87, (62, 44, 58), radius=19)
    icon(p, "play", -58, -106, CREAM, 0.6)
    p.text(10, -106, "Chạm để nghe", F16, CREAM)
    p.target(-C, -C, C, SPLIT_TOP, "NGHE TIẾP", (20, 140, 60))
    p.target(-C, SPLIT_TOP, -half, C, "NÓI", (230, 40, 60))
    p.target(half, SPLIT_TOP, C, C, "ĐỔI", (40, 80, 220))
    return p.finish()


def screen_switch() -> Image.Image:
    p = Panel()
    p.ring(PEACH, 200)
    p.face(compact=True, gaze_y=5)
    p.text(0, -(SAFE_R - 42), "Đổi truyện khác?", F20, INK)
    p.text(0, -(SAFE_R - 66), "Tốn 1 cà rốt • còn 5", F16, ORANGE)
    half = SEG_GAP // 2
    p.rect(-C, SPLIT_TOP, -half, C, PEACH, radius=40)
    p.rect(half, SPLIT_TOP, C, C, MINT, radius=40)
    ly = (SPLIT_TOP + SAFE_R) // 2 - 12
    lx = -((int(safe_half(ly)) + half) // 2 - 6)
    icon(p, "next", lx, ly - 30, BG_DARK)
    p.text(lx, ly, "Đổi", F20, BG_DARK)
    p.text(lx - 12, ly + 24, "-1", F20, BG_DARK)
    p.paste(grid_to_img(PARTS["CARROT"], 2), lx + 14, ly + 24)
    rx, ry = -lx, ly
    icon(p, "play", rx, ry - 30, BG_DARK)
    p.text(rx, ry + 12, "Nghe\ntiếp", F20, BG_DARK)
    p.target(-C, SPLIT_TOP, -half, C, "ĐỔI", (230, 40, 60))
    p.target(half, SPLIT_TOP, C, C, "NGHE TIẾP", (40, 80, 220))
    return p.finish()


def screen_task() -> Image.Image:
    p = Panel()
    p.ring(MINT, 250)
    p.face(eye="HAPPY", mouth="CHEW_1", dy=TASK_FACE_DY)
    p.paste(grid_to_img(PARTS["CARROT"], 3), 58, 16)
    p.text(0, -(SAFE_R - 40), "08:42", F28, INK)
    p.rect(-C, BOTTOM_SEG_TOP, C, C, MINT, radius=36)
    cy = (BOTTOM_SEG_TOP + SAFE_R) // 2 - 4
    icon(p, "ok", 0, cy - 14, BG_DARK)
    p.text(0, cy + 16, "Xong rồi!", F20, BG_DARK)
    p.target(-C, BOTTOM_SEG_TOP, C, C, "XONG", (230, 40, 60))
    return p.finish()


def screen_no_carrots() -> Image.Image:
    p = Panel()
    p.ring(CORAL, 360)
    p.face(eye="SAD", mouth="SOFT_SAD", dy=TASK_FACE_DY)
    p.text(0, -(SAFE_R - 42), "Hết cà rốt rồi!", F20, INK)
    p.rect(-C, BOTTOM_SEG_TOP, C, C, PEACH, radius=36)
    cy = (BOTTOM_SEG_TOP + SAFE_R) // 2 - 4
    icon(p, "home", 0, cy - 14, BG_DARK)
    p.text(0, cy + 16, "Về màn chính", F20, BG_DARK)
    p.target(-C, BOTTOM_SEG_TOP, C, C, "VỀ", (230, 40, 60))
    p.target(-C, -C, C, BOTTOM_SEG_TOP, "CẢ MẶT CŨNG VỀ", (20, 140, 60))
    return p.finish()


def parent_frame(p: Panel, tab: int, header: str, hint: str):
    p.ring((49, 55, 102), 0)
    p.text(0, -(SAFE_R - 42), header, F16, PEACH)
    p.text(0, -(SAFE_R - 64), hint, F16, MUTED)
    tx0 = [-C, -50, 54]
    tx1 = [-54, 50, C]
    ly = PARENT_TAB_TOP + 30
    side = (int(safe_half(ly)) + 54) // 2 + 2
    tlx = [-side, 0, side]
    for i, name in enumerate(["Việc", "Ví", "Máy"]):
        p.rect(tx0[i], PARENT_TAB_TOP, tx1[i], C, PEACH if i == tab else CARD_SOFT, radius=22)
        p.text(tlx[i], ly, name, F20, BG_DARK if i == tab else CREAM)
        p.target(tx0[i], PARENT_TAB_TOP, tx1[i], C, "", (40, 80, 220))


def pill(p: Panel, cx, cy, w, h, col, txt, font=F20, fg=BG_DARK, radius=22, label="", tcol=(230, 40, 60)):
    p.rect(cx - w // 2, cy - h // 2, cx + w // 2, cy + h // 2, col, radius=radius)
    p.text(cx, cy, txt, font, fg)
    p.target(cx - w // 2, cy - h // 2, cx + w // 2, cy + h // 2, label, tcol)


def screen_parent_tasks() -> Image.Image:
    p = Panel(bg=PARENT_BG)
    parent_frame(p, 0, "Phụ Huynh • Nhiệm Vụ", "Quẹt phải để về Bé Thỏ")
    names = ["Ăn cơm", "Đánh răng", "Dọn đồ chơi", "Đi ngủ"]
    cols = [PEACH, SKY, MINT, LAVENDER]
    pos = [(-63, -42), (63, -42), (-63, 22), (63, 22)]
    for i in range(4):
        pill(p, pos[i][0], pos[i][1], 122, 58, cols[i], names[i], F16, radius=18, label="" if i else "")
    vw, vh = 122, 58
    p.text(0, 58, f"nút {vw}x{vh}px ({vw / PX_PER_MM:.0f}x{vh / PX_PER_MM:.0f}mm) • tab ≥76x84px", F13, (255, 120, 120))
    return p.finish()


def screen_parent_approve() -> Image.Image:
    p = Panel(bg=PARENT_BG)
    parent_frame(p, 0, "Phụ Huynh • Nhiệm Vụ", "Giữ 1.5s xác nhận • Quẹt phải")
    # hold ring partially filled
    r0, r1 = C - SAFE_R + 2, C + SAFE_R - 2
    p._late_arcs = [(([r0, r0, r1, r1],), dict(start=-90, end=-90 + 150, fill=MINT, width=12))]
    p.text(0, -62, "Chờ duyệt: Đánh răng", F20, CREAM)
    pill(p, -63, -6, 122, 64, MINT, "Tốt (+1)", label="GIỮ")
    pill(p, 63, -6, 122, 64, CORAL, "Chưa tốt", label="GIỮ")
    pill(p, 0, 46, 150, 38, CARD_SOFT, "Bỏ qua", F16, CREAM, radius=19)
    return p.finish()


def main() -> None:
    screens = [
        (screen_playing_old(), "TRƯỚC (v0.5): đang kể", "nút nhỏ ở cằm, dễ bấm trượt"),
        (screen_playing_hint(), "Đang kể + gợi ý (5 lần đầu)", "chạm=dừng • giữ=nói • quẹt"),
        (screen_playing_flash(), "Chạm mặt → phản hồi lớn", "Dừng / Nghe tiếp / Âm lượng"),
        (screen_paused(), "Tạm dừng: 2 nửa lớn", "mặt trên = nghe tiếp"),
        (screen_switch(), "Xác nhận đổi truyện", "nửa trái Đổi • nửa phải Nghe tiếp"),
        (screen_task(), "Nhiệm vụ: Xong rồi!", "dải dưới toàn chiều ngang"),
        (screen_no_carrots(), "Hết cà rốt", "Về màn chính (cả mặt cũng về)"),
        (screen_parent_tasks(), "Phụ huynh: Việc", "nút 122x58, tab dải dưới"),
        (screen_parent_approve(), "Phụ huynh: duyệt", "giữ 1.5s, vòng sáng đầy dần"),
    ]
    cols = 3
    tile_w, tile_h = 400, 450
    rows = (len(screens) + cols - 1) // cols
    sheet = Image.new("RGBA", (cols * tile_w, rows * tile_h + 70), (24, 26, 46, 255))
    d = ImageDraw.Draw(sheet)
    d.text((20, 18), "Bé Thỏ v0.6 — nút to, chạm cả mặt (vùng chạm = viền đứt; ngoài vòng tròn mờ = vỏ che)",
           font=load_font(22, bold=True), fill=(255, 247, 237))
    for i, (img, t1, t2) in enumerate(screens):
        x = (i % cols) * tile_w + 20
        y = (i // cols) * tile_h + 70
        sheet.alpha_composite(img, (x, y))
        d.text((x, y + 368), t1, font=load_font(19, bold=True), fill=(255, 200, 150))
        d.text((x, y + 394), t2, font=load_font(16), fill=(190, 200, 240))
    sheet.save(OUT)
    print(f"wrote {OUT}")


if __name__ == "__main__":
    main()
