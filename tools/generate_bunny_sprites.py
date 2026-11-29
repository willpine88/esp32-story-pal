"""Generate adorable Bé Thỏ pixel-art preview sheet and animated GIF for ESP32 Story Pal (M3 prep).

Outputs:
  - tools/preview_bunny_states.png : 3x2 labeled showcase of all 6 states on round 360x360 framing
  - tools/preview_bunny.gif        : Animated pixel-art GIF cycling through all 6 states
"""

from __future__ import annotations

from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

OUT_DIR = Path(__file__).resolve().parent

# Pastel night-sky palette matching ESP32 Story Pal UI (#1A1D3A)
PAL = {
    ".": None,
    "o": (45, 36, 62, 255),       # soft dark plum pixel outline
    "w": (255, 248, 238, 255),    # warm cream bunny fur
    "s": (238, 224, 210, 255),    # fur shading
    "p": (252, 178, 204, 255),    # soft pink inner ear & cheeks
    "r": (244, 134, 168, 255),    # deeper rosy pink nose/blush
    "e": (34, 28, 52, 255),       # glossy dark eyes
    "h": (255, 255, 255, 255),    # eye sparkle highlight
    "c": (255, 180, 123, 255),    # warm peach scarf / storybook / star
    "d": (228, 132, 74, 255),     # scarf shadow / book spine
    "m": (110, 231, 183, 255),    # mint sound wave / sparkle
    "k": (125, 211, 252, 255),    # sky blue wave / Zzz / nightcap
    "v": (196, 181, 253, 255),    # lavender nightcap / music note
    "y": (254, 240, 138, 255),    # pale star yellow
    "b": (254, 215, 170, 255),    # cream book page
    "g": (255, 210, 63, 255),     # bright golden sun / warm lamp glow
    "a": (255, 138, 76, 255),     # warm sunrise / sunset amber
}

BG_HEX = (26, 29, 58, 255)       # #1A1D3A
CARD_HEX = (38, 43, 82, 255)     # #262B52
RING_COLORS = {
    "IDLE": (255, 180, 123, 255),
    "LISTENING": (110, 231, 183, 255),
    "THINKING": (196, 181, 253, 255),
    "PLAYING": (255, 180, 123, 255),
    "REJECT": (252, 165, 165, 255),
    "SLEEP": (125, 211, 252, 255),
    "MORNING": (253, 186, 116, 255),
    "NOON": (254, 240, 138, 255),
    "AFTERNOON": (255, 180, 123, 255),
    "EVENING": (253, 186, 116, 255),
}

STATE_LABELS = [
    ("IDLE", "1. IDLE — Sẵn sàng kể chuyện"),
    ("LISTENING", "2. LISTENING — Thỏ đang nghe"),
    ("THINKING", "3. THINKING — Đang tìm chuyện"),
    ("PLAYING", "4. PLAYING — Đang kể chuyện"),
    ("REJECT", "5. REJECT — Từ chối dịu dàng"),
    ("SLEEP", "6. SLEEP — Đêm: Chúc bé ngủ ngon"),
]

# Full ordered export list matching firmware bunny_state_t enum
EXPORT_STATES = [
    "IDLE",
    "LISTENING",
    "THINKING",
    "PLAYING",
    "REJECT",
    "SLEEP",
    "MORNING",
    "NOON",
    "AFTERNOON",
    "EVENING",
]

DAY_SLOT_PREVIEWS = [
    (
        "MORNING",
        "07:30",
        "Chào buổi sáng!",
        "Chạm vào Bé Thỏ để nghe truyện nhé",
        (34, 48, 86, 255),
        (253, 186, 116, 255),
        "Sáng (05:00–10:59)",
    ),
    (
        "NOON",
        "12:15",
        "Bé Thỏ nghỉ trưa một chút",
        "Chạm để nghe truyện nha",
        (32, 60, 98, 255),
        (254, 240, 138, 255),
        "Trưa (11:00–13:59)",
    ),
    (
        "AFTERNOON",
        "15:40",
        "Bé Thỏ đang chờ bé",
        "Chạm để nghe truyện nhé",
        (38, 55, 92, 255),
        (255, 180, 123, 255),
        "Chiều (14:00–17:59)",
    ),
    (
        "EVENING",
        "19:15",
        "Buổi tối vui vẻ!",
        "Nghe một truyện trước khi ngủ nhé",
        (41, 33, 69, 255),
        (253, 186, 116, 255),
        "Tối (18:00–20:29)",
    ),
    (
        "SLEEP",
        "21:00",
        "Chúc bé ngủ ngon",
        "Chạm để đánh thức Bé Thỏ",
        (26, 29, 58, 255),
        (125, 211, 252, 255),
        "Đêm (20:30–04:59)",
    ),
    (
        "IDLE",
        "",
        "Bé Thỏ Kể Chuyện",
        "Chạm vào Bé Thỏ để nghe truyện nhé",
        (26, 29, 58, 255),
        (255, 180, 123, 255),
        "Chưa có giờ (Trung tính)",
    ),
]


def new_canvas(size: int = 36) -> list[list[str]]:
    return [["." for _ in range(size)] for _ in range(size)]


def put(grid: list[list[str]], x: int, y: int, ch: str) -> None:
    h = len(grid)
    w = len(grid[0])
    if 0 <= x < w and 0 <= y < h:
        grid[y][x] = ch


def fill_rect(grid: list[list[str]], x0: int, y0: int, w: int, h: int, ch: str) -> None:
    for y in range(y0, y0 + h):
        for x in range(x0, x0 + w):
            put(grid, x, y, ch)


def fill_oval(grid: list[list[str]], cx: float, cy: float, rx: float, ry: float, ch: str) -> None:
    h = len(grid)
    w = len(grid[0])
    for y in range(h):
        for x in range(w):
            dx = (x - cx) / rx
            dy = (y - cy) / ry
            if dx * dx + dy * dy <= 1.0:
                grid[y][x] = ch


def add_outline(grid: list[list[str]], outline_ch: str = "o") -> None:
    """Add crisp 1-pixel soft dark outline around solid bunny pixels."""
    h = len(grid)
    w = len(grid[0])
    solid = {"w", "s", "p", "r", "e", "h", "c", "d", "b"}
    to_outline: list[tuple[int, int]] = []
    for y in range(h):
        for x in range(w):
            if grid[y][x] != ".":
                continue
            for nx, ny in ((x - 1, y), (x + 1, y), (x, y - 1), (x, y + 1)):
                if 0 <= nx < w and 0 <= ny < h and grid[ny][nx] in solid:
                    to_outline.append((x, y))
                    break
    for x, y in to_outline:
        grid[y][x] = outline_ch


def draw_star(grid: list[list[str]], cx: int, cy: int, ch: str = "y", big: bool = False) -> None:
    put(grid, cx, cy, ch)
    if big:
        for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            put(grid, cx + dx, cy + dy, ch)


def draw_base_bunny(
    grid: list[list[str]],
    *,
    dy: int = 0,
    left_ear_tilt: int = 0,
    right_ear_tilt: int = 0,
    eyes: str = "open",
    mouth: str = "smile",
    scarf_color: str = "c",
    left_paw_up: bool = False,
    right_paw_up: bool = False,
) -> None:
    cx = 17
    head_y = 16 + dy

    # Ears
    for side, tilt in ((-1, left_ear_tilt), (1, right_ear_tilt)):
        ex = cx + side * 4
        for row in range(9):
            shift = (tilt * (8 - row)) // 4
            yy = head_y - 12 + row
            fill_rect(grid, ex + shift - 1, yy, 3, 1, "w")
            if 2 <= row <= 7:
                put(grid, ex + shift, yy, "p")

    # Plump body
    fill_oval(grid, cx, head_y + 9, 6.2, 5.2, "w")
    fill_oval(grid, cx, head_y + 10.5, 5.4, 3.0, "s")
    fill_oval(grid, cx, head_y + 9.2, 4.0, 3.2, "w")

    # Cute feet
    fill_oval(grid, cx - 4, head_y + 13.5, 2.3, 1.5, "w")
    fill_oval(grid, cx + 4, head_y + 13.5, 2.3, 1.5, "w")
    put(grid, cx - 4, head_y + 14, "p")
    put(grid, cx + 4, head_y + 14, "p")

    # Scarf around neck
    fill_rect(grid, cx - 5, head_y + 5, 11, 2, scarf_color)
    fill_rect(grid, cx + 2, head_y + 7, 2, 3, "d")

    # Round chubby head
    fill_oval(grid, cx, head_y, 7.6, 6.2, "w")
    # Subtle chin shade
    for x in range(cx - 5, cx + 6):
        if grid[head_y + 5][x] == "w":
            put(grid, x, head_y + 5, "s")

    # Cheeks
    fill_rect(grid, cx - 6, head_y + 1, 2, 2, "p")
    fill_rect(grid, cx + 5, head_y + 1, 2, 2, "p")

    # Eyes (symmetrical around cx=17)
    if eyes == "open":
        for ex in (cx - 4, cx + 3):
            fill_rect(grid, ex, head_y - 2, 2, 3, "e")
            put(grid, ex, head_y - 2, "h")
    elif eyes == "blink":
        for ex in (cx - 4, cx + 3):
            fill_rect(grid, ex, head_y - 1, 2, 1, "e")
    elif eyes == "happy":
        for ex in (cx - 4, cx + 3):
            put(grid, ex - 1, head_y, "e")
            put(grid, ex, head_y - 1, "e")
            put(grid, ex + 1, head_y, "e")
    elif eyes == "wide":
        for ex in (cx - 4, cx + 3):
            fill_rect(grid, ex, head_y - 2, 2, 3, "e")
            put(grid, ex, head_y - 2, "h")
            put(grid, ex + 1, head_y, "h")

    # Little nose & mouth
    put(grid, cx, head_y + 1, "r")
    if mouth == "smile":
        put(grid, cx - 1, head_y + 2, "o")
        put(grid, cx + 1, head_y + 2, "o")
    elif mouth == "open":
        fill_rect(grid, cx, head_y + 2, 1, 2, "r")
    elif mouth == "shy":
        put(grid, cx, head_y + 2, "o")

    # Paws
    if left_paw_up:
        fill_oval(grid, cx - 7, head_y + 6, 2.0, 2.0, "w")
    else:
        fill_oval(grid, cx - 5, head_y + 9, 1.8, 1.6, "w")

    if right_paw_up:
        fill_oval(grid, cx + 7, head_y + 5, 2.0, 2.2, "w")
    else:
        fill_oval(grid, cx + 5, head_y + 9, 1.8, 1.6, "w")

    add_outline(grid)


def draw_bunny_frame(state: str, frame: int) -> Image.Image:
    g = new_canvas(36)

    if state == "IDLE":
        blink = frame == 3
        bob = 1 if frame in (1, 2) else 0
        draw_base_bunny(
            g,
            dy=bob,
            left_ear_tilt=-1 if frame % 2 == 0 else 0,
            right_ear_tilt=1 if frame == 2 else 0,
            eyes="blink" if blink else "open",
            mouth="smile",
        )
        draw_star(g, 5, 6, "y", big=(frame % 2 == 0))
        draw_star(g, 30, 8, "k", big=(frame % 2 == 1))
        draw_star(g, 29, 27, "y", big=False)

    elif state == "LISTENING":
        bob = -1 if frame % 2 == 0 else 0
        draw_base_bunny(
            g,
            dy=bob,
            left_ear_tilt=-2,
            right_ear_tilt=2,
            eyes="wide",
            mouth="open" if frame % 2 == 1 else "smile",
            scarf_color="m",
        )
        # Pulsing mint/sky sound wave arcs beside ears
        wave_r = 1 + (frame % 3)
        for side in (-1, 1):
            wx = 17 + side * (11 + wave_r)
            col = "m" if wave_r % 2 == 1 else "k"
            for wy in range(11, 18):
                if wy in (11, 17):
                    put(g, wx - side, wy, col)
                else:
                    put(g, wx, wy, col)
        draw_star(g, 7, 28, "m", big=(frame % 2 == 0))
        draw_star(g, 28, 28, "k", big=(frame % 2 == 1))

    elif state == "THINKING":
        draw_base_bunny(
            g,
            dy=0,
            left_ear_tilt=-2,
            right_ear_tilt=-1,
            eyes="open",
            mouth="shy",
            scarf_color="v",
            right_paw_up=True,
        )
        # Floating lavender/yellow thinking sparkles & question mark
        dots = [(26, 9), (28, 6), (30, 4)]
        for idx, (dx, dy_p) in enumerate(dots):
            if idx <= (frame % 3):
                draw_star(g, dx, dy_p, "y" if idx == 2 else "v", big=(idx == 2))
        draw_star(g, 6, 9 + (frame % 2), "k", big=False)

    elif state == "PLAYING":
        bob = 1 if frame % 2 == 1 else 0
        draw_base_bunny(
            g,
            dy=bob,
            left_ear_tilt=-1 if frame % 2 == 0 else 1,
            right_ear_tilt=1 if frame % 2 == 0 else -1,
            eyes="happy",
            mouth="open" if frame in (0, 2) else "smile",
            scarf_color="c",
        )
        # Cute open storybook held in front
        by = 24 + bob
        fill_rect(g, 11, by, 13, 6, "d")
        fill_rect(g, 12, by + 1, 5, 4, "b")
        fill_rect(g, 18, by + 1, 5, 4, "b")
        # Floating musical notes
        ny = 7 - (frame % 3)
        for nx, col in ((6, "c"), (29, "v")):
            put(g, nx, ny + 2, col)
            put(g, nx + 1, ny + 2, col)
            put(g, nx + 1, ny + 1, col)
            put(g, nx + 1, ny, col)
            put(g, nx + 2, ny, col)

    elif state == "REJECT":
        wave = frame % 2 == 0
        draw_base_bunny(
            g,
            dy=0,
            left_ear_tilt=-2,
            right_ear_tilt=2,
            eyes="happy" if wave else "open",
            mouth="shy",
            scarf_color="p",
            right_paw_up=True,
            left_paw_up=not wave,
        )
        # Gentle pastel heart above head (warm, non-scary refusal)
        hx, hy = 27, 8 + (0 if wave else 1)
        for dx, dy_h in ((-1, 0), (1, 0), (-1, 1), (0, 1), (1, 1), (0, 2)):
            put(g, hx + dx, hy + dy_h, "r")
        draw_star(g, 7, 10, "y", big=False)

    elif state == "SLEEP":
        # Cozy sleepy bunny with relaxed ears, pastel nightcap, moon & Zzz
        dy = 3 + (1 if frame in (1, 2) else 0)
        draw_base_bunny(
            g,
            dy=dy,
            left_ear_tilt=-1,
            right_ear_tilt=1,
            eyes="blink",
            mouth="shy",
            scarf_color="k",
        )
        # Cute little nightcap sitting neatly between ears
        fill_rect(g, 14, 10 + dy - 3, 7, 3, "v")
        fill_rect(g, 16, 8 + dy - 3, 4, 2, "v")
        put(g, 20, 8 + dy - 3, "y")
        # Crescent moon clearly separated at top-left
        for mx, my in ((4, 4), (3, 5), (3, 6), (3, 7), (4, 8), (5, 8), (5, 4)):
            put(g, mx, my, "y")
        # Twinkling night stars alongside moon
        draw_star(g, 9, 4, "y", big=(frame % 2 == 0))
        draw_star(g, 6, 13, "k", big=(frame % 2 == 1))
        # Floating Zzz clearly separated at top-right
        z_shift = frame % 3
        zx, zy = 27, 8 - z_shift
        for dx, dy_z in ((0, 0), (1, 0), (2, 0), (1, 1), (0, 2), (1, 2), (2, 2)):
            put(g, zx + dx, zy + dy_z, "k")
        if frame >= 1:
            for dx, dy_z in ((0, 0), (1, 0), (0, 1), (1, 1)):
                put(g, 31 + dx, 4 - (z_shift // 2) + dy_z, "v")

    elif state == "MORNING":
        # Sun rising at top-left horizon + cheerful awake Bé Thỏ waving good morning
        blink = frame == 3
        bob = 1 if frame in (1, 2) else 0
        draw_base_bunny(
            g,
            dy=bob,
            left_ear_tilt=-1 if frame % 2 == 0 else 0,
            right_ear_tilt=1 if frame % 2 == 1 else 0,
            eyes="blink" if blink else "open",
            mouth="smile",
            scarf_color="c",
            right_paw_up=(frame in (0, 2)),
        )
        # Rising sun (top-left) peeking over soft dawn cloud wisp
        sy = 7 - (1 if frame in (1, 2) else 0)
        fill_oval(g, 5.0, float(sy), 2.6, 2.4, "g")
        fill_rect(g, 4, sy - 1, 3, 2, "y")
        # Sunrise rays
        ray_pts = [(5, sy - 4), (2, sy - 3), (8, sy - 3), (1, sy), (9, sy)]
        for idx, (rx, ry) in enumerate(ray_pts):
            if (idx + frame) % 2 == 0:
                put(g, rx, ry, "a")
            else:
                put(g, rx, ry, "y")
        # Soft rosy dawn horizon cloud beneath sun
        fill_rect(g, 1, 10, 9, 2, "p")
        fill_rect(g, 2, 9, 7, 1, "w")
        # Fresh morning sparkle at top-right
        draw_star(g, 30, 6, "y", big=(frame % 2 == 0))
        draw_star(g, 29, 27, "k", big=False)

    elif state == "NOON":
        # Bright midday sun at top-right + drifting cloud + relaxed awake Bé Thỏ
        blink = frame == 3
        bob = 1 if frame in (1, 2) else 0
        draw_base_bunny(
            g,
            dy=bob,
            left_ear_tilt=0,
            right_ear_tilt=1 if frame == 2 else 0,
            eyes="blink" if blink else "happy",
            mouth="smile",
            scarf_color="m",
        )
        # High midday sun at top-right (cx=30, cy=5)
        fill_oval(g, 30.0, 5.0, 2.3, 2.3, "g")
        fill_rect(g, 29, 4, 3, 2, "y")
        cardinal_rays = [(30, 1), (30, 9), (26, 5), (34, 5)]
        diag_rays = [(27, 2), (33, 2), (27, 8), (33, 8)]
        for rx, ry in (cardinal_rays if frame % 2 == 0 else diag_rays):
            put(g, rx, ry, "y")
        for rx, ry in (diag_rays if frame % 2 == 0 else cardinal_rays):
            put(g, rx, ry, "a")
        # Fluffy little daytime cloud at top-left drifting by 1px
        cx_c = 2 + (1 if frame in (1, 2) else 0)
        fill_rect(g, cx_c + 1, 5, 5, 2, "w")
        fill_rect(g, cx_c, 6, 7, 2, "w")
        fill_rect(g, cx_c + 1, 8, 5, 1, "k")

    elif state == "AFTERNOON":
        # Warm golden afternoon sun + perky awake Bé Thỏ waiting for storytime
        blink = frame == 3
        bob = 1 if frame in (1, 2) else 0
        draw_base_bunny(
            g,
            dy=bob,
            left_ear_tilt=-1 if frame % 2 == 0 else 1,
            right_ear_tilt=1 if frame % 2 == 0 else 0,
            eyes="blink" if blink else "open",
            mouth="smile",
            scarf_color="c",
            left_paw_up=(frame == 1),
        )
        # Golden afternoon sun at top-left (cx=5, cy=5)
        fill_oval(g, 5.0, 5.0, 2.5, 2.5, "a")
        fill_oval(g, 5.0, 5.0, 1.6, 1.6, "g")
        put(g, 5, 5, "y")
        rays = [(5, 1), (5, 9), (1, 5), (9, 5), (2, 2), (8, 2), (2, 8), (8, 8)]
        for idx, (rx, ry) in enumerate(rays):
            if (idx + frame) % 2 == 0:
                put(g, rx, ry, "g")
        # Playful warm afternoon sparkles
        draw_star(g, 30, 7, "y", big=(frame % 2 == 0))
        draw_star(g, 30, 26, "m", big=(frame % 2 == 1))

    elif state == "EVENING":
        # Cozy sunset glow + warm glowing bedside lamp + awake Bé Thỏ ready for bedtime story
        blink = frame == 3
        bob = 1 if frame in (1, 2) else 0
        draw_base_bunny(
            g,
            dy=bob,
            left_ear_tilt=-1 if frame % 2 == 0 else 0,
            right_ear_tilt=0,
            eyes="blink" if blink else "open",
            mouth="smile",
            scarf_color="v",
        )
        # Sunset / early evening star at top-left
        fill_oval(g, 4.5, 8.5, 2.2, 1.4, "a")
        fill_rect(g, 2, 9, 6, 1, "c")
        draw_star(g, 6, 4, "y", big=(frame % 2 == 0))
        # Cozy bedside lamp on right (x=27..33, y=19..31)
        # Lampshade
        fill_rect(g, 28, 20, 5, 1, "a")
        fill_rect(g, 27, 21, 7, 3, "a")
        fill_rect(g, 28, 22, 5, 2, "g")
        # Warm light glow under shade (gentle twinkle)
        glow_col = "y" if frame % 2 == 0 else "g"
        fill_rect(g, 28, 24, 5, 1, glow_col)
        if frame % 2 == 0:
            put(g, 26, 23, "y")
            put(g, 34, 23, "y")
            put(g, 30, 18, "y")
        # Lamp stem & base
        fill_rect(g, 30, 25, 1, 5, "d")
        fill_rect(g, 28, 30, 5, 2, "d")
        put(g, 29, 30, "c")

    img = Image.new("RGBA", (36, 36), (0, 0, 0, 0))
    px = img.load()
    for y in range(36):
        for x in range(36):
            color = PAL.get(g[y][x])
            if color is not None:
                px[x, y] = color
    return img


def load_font(size: int, bold: bool = False) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    candidates = (
        (r"C:\Windows\Fonts\segoeuib.ttf", r"C:\Windows\Fonts\arialbd.ttf")
        if bold
        else (r"C:\Windows\Fonts\segoeui.ttf", r"C:\Windows\Fonts\arial.ttf")
    )
    for candidate in candidates:
        if Path(candidate).is_file():
            return ImageFont.truetype(candidate, size)
    return ImageFont.load_default()


def wrap_text(draw: ImageDraw.ImageDraw, text: str, font: ImageFont.ImageFont, max_width: int) -> list[str]:
    words = text.split()
    lines: list[str] = []
    cur = ""
    for w in words:
        test = f"{cur} {w}".strip()
        bbox = draw.textbbox((0, 0), test, font=font)
        if bbox[2] - bbox[0] <= max_width or not cur:
            cur = test
        else:
            lines.append(cur)
            cur = w
    if cur:
        lines.append(cur)
    return lines


def render_round_tile(state: str, label: str, frame: int, tile_size: int = 260) -> Image.Image:
    tile = Image.new("RGBA", (tile_size, tile_size + 40), (18, 20, 42, 255))
    draw = ImageDraw.Draw(tile)

    # Round watch bezel preview
    pad = 12
    draw.ellipse(
        [pad, pad, tile_size - pad, tile_size - pad],
        fill=BG_HEX,
        outline=RING_COLORS[state],
        width=5,
    )

    sprite = draw_bunny_frame(state, frame)
    scale = 5  # 36 * 5 = 180 px crisp pixel art
    upscaled = sprite.resize((36 * scale, 36 * scale), Image.Resampling.NEAREST)
    ox = (tile_size - upscaled.width) // 2
    oy = (tile_size - upscaled.height) // 2
    tile.alpha_composite(upscaled, (ox, oy))

    font = load_font(15, bold=False)
    bbox = draw.textbbox((0, 0), label, font=font)
    tw = bbox[2] - bbox[0]
    draw.text(((tile_size - tw) // 2, tile_size + 8), label, fill=(255, 247, 237, 255), font=font)
    return tile


def render_day_slot_screen(
    state: str,
    clock_str: str,
    headline: str,
    subtitle: str,
    bg_rgba: tuple[int, int, int, int],
    ring_rgba: tuple[int, int, int, int],
    caption: str,
    frame: int = 0,
) -> Image.Image:
    """Render a 1:1 360x360 round LCD rest-screen mockup matching firmware/main/ui.cpp."""
    scr_sz = 360
    tile = Image.new("RGBA", (scr_sz, scr_sz + 42), (14, 16, 34, 255))
    draw = ImageDraw.Draw(tile)

    # Round 360x360 display mask + outer 8px ring arc (348px diameter)
    draw.ellipse([2, 2, scr_sz - 2, scr_sz - 2], fill=bg_rgba)
    draw.ellipse([6, 6, scr_sz - 6, scr_sz - 6], outline=(38, 43, 82, 255), width=8)
    draw.ellipse([6, 6, scr_sz - 6, scr_sz - 6], outline=ring_rgba, width=4)

    # Top connectivity dot (mint = backend ready)
    draw.ellipse([175, 16, 185, 26], fill=(110, 231, 183, 255))

    # Optional HH:MM local time label near top
    f_clock = load_font(16, bold=False)
    if clock_str:
        cb = draw.textbbox((0, 0), clock_str, font=f_clock)
        draw.text(((scr_sz - (cb[2] - cb[0])) // 2, 30), clock_str, fill=(165, 180, 252, 255), font=f_clock)

    # 144x144 pixel-art Bé Thỏ scene aligned at center y - 48
    sprite = draw_bunny_frame(state, frame)
    upscaled = sprite.resize((144, 144), Image.Resampling.NEAREST)
    ox = (scr_sz - 144) // 2
    oy = (scr_sz - 144) // 2 - 48
    tile.alpha_composite(upscaled, (ox, oy))

    # Headline (20px bold, centered at y + 40 -> y=220 center)
    f_head = load_font(20, bold=True)
    hb = draw.textbbox((0, 0), headline, font=f_head)
    draw.text(
        ((scr_sz - (hb[2] - hb[0])) // 2, 208),
        headline,
        fill=(255, 247, 237, 255),
        font=f_head,
    )

    # Wrapped subtitle (16px regular, max width 246px, starting y=244)
    f_sub = load_font(16, bold=False)
    sub_lines = wrap_text(draw, subtitle, f_sub, 246)
    sy = 244 if len(sub_lines) > 1 else 252
    for line in sub_lines:
        lb = draw.textbbox((0, 0), line, font=f_sub)
        draw.text(((scr_sz - (lb[2] - lb[0])) // 2, sy), line, fill=(199, 210, 254, 255), font=f_sub)
        sy += 22

    # External caption below round bezel
    f_cap = load_font(16, bold=True)
    capb = draw.textbbox((0, 0), caption, font=f_cap)
    draw.text(((scr_sz - (capb[2] - capb[0])) // 2, scr_sz + 10), caption, fill=ring_rgba, font=f_cap)
    return tile


def render_day_slots_sheet() -> None:
    """Generate 3x2 sheet previewing all 5 time-of-day rest screens + unknown-time neutral screen."""
    tile_w, tile_h = 360, 402
    cols, rows = 3, 2
    margin = 24
    header_h = 64
    sheet_w = cols * tile_w + (cols + 1) * margin
    sheet_h = header_h + rows * tile_h + (rows + 1) * margin

    sheet = Image.new("RGBA", (sheet_w, sheet_h), (14, 16, 34, 255))
    draw = ImageDraw.Draw(sheet)
    title_font = load_font(26, bold=True)
    title_text = "Màn Nghỉ Bé Thỏ Theo Khung Giờ (360×360 Round LCD Preview — v0.3.0)"
    tb = draw.textbbox((0, 0), title_text, font=title_font)
    draw.text(((sheet_w - (tb[2] - tb[0])) // 2, 18), title_text, fill=(255, 180, 123, 255), font=title_font)

    static_frames = {"MORNING": 0, "NOON": 0, "AFTERNOON": 1, "EVENING": 0, "SLEEP": 2, "IDLE": 0}
    for idx, (state, clk, head, sub, bg_c, ring_c, cap) in enumerate(DAY_SLOT_PREVIEWS):
        r, c = divmod(idx, cols)
        tile = render_day_slot_screen(
            state, clk, head, sub, bg_c, ring_c, cap, frame=static_frames.get(state, 0)
        )
        x = margin + c * (tile_w + margin)
        y = header_h + margin + r * (tile_h + margin)
        sheet.alpha_composite(tile, (x, y))

    out_png = OUT_DIR / "preview_day_slots.png"
    sheet.convert("RGB").save(out_png)
    print(f"Generated: {out_png}")


def main() -> None:
    tile_w, tile_h = 260, 300
    cols, rows = 3, 2
    margin = 20
    header_h = 56
    sheet_w = cols * tile_w + (cols + 1) * margin
    sheet_h = header_h + rows * tile_h + (rows + 1) * margin

    sheet = Image.new("RGBA", (sheet_w, sheet_h), (14, 16, 34, 255))
    draw = ImageDraw.Draw(sheet)

    title_font = load_font(24, bold=True)

    title_text = "Bé Thỏ Pixel Art — 6 Trạng Thái ESP32 Story Pal"
    tb = draw.textbbox((0, 0), title_text, font=title_font)
    draw.text(((sheet_w - (tb[2] - tb[0])) // 2, 16), title_text, fill=(255, 180, 123, 255), font=title_font)

    static_frames = {"THINKING": 2, "SLEEP": 2}
    for idx, (state, label) in enumerate(STATE_LABELS):
        r, c = divmod(idx, cols)
        tile = render_round_tile(state, label, frame=static_frames.get(state, 0), tile_size=tile_w)
        x = margin + c * (tile_w + margin)
        y = header_h + margin + r * (tile_h + margin)
        sheet.alpha_composite(tile, (x, y))

    states_png = OUT_DIR / "preview_bunny_states.png"
    sheet.convert("RGB").save(states_png)

    # Animated GIF cycling through all 6 states (4 frames each = 24 frames)
    gif_frames: list[Image.Image] = []
    for state, label in STATE_LABELS:
        for f in range(4):
            frame_img = render_round_tile(state, label, frame=f, tile_size=300)
            gif_frames.append(frame_img.convert("P", palette=Image.Palette.ADAPTIVE, colors=64))

    gif_path = OUT_DIR / "preview_bunny.gif"
    gif_frames[0].save(
        gif_path,
        save_all=True,
        append_images=gif_frames[1:],
        duration=260,
        loop=0,
        optimize=False,
    )
    print(f"Generated: {states_png}")
    print(f"Generated: {gif_path}")

    render_day_slots_sheet()
    export_c_header()


def rgb888_to_rgb565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def export_c_header() -> None:
    """Export indexed 36x36 frames + RGB565/alpha palette to firmware/main/assets/bunny_sprites.h."""
    keys = list(PAL.keys())
    key_to_idx = {k: i for i, k in enumerate(keys)}
    pal565 = []
    alpha = []
    for k in keys:
        rgba = PAL[k]
        if rgba is None:
            pal565.append(0)
            alpha.append(0)
        else:
            pal565.append(rgb888_to_rgb565(rgba[0], rgba[1], rgba[2]))
            alpha.append(rgba[3])

    out_header = OUT_DIR.parent / "firmware" / "main" / "assets" / "bunny_sprites.h"
    out_header.parent.mkdir(parents=True, exist_ok=True)

    lines = [
        "/* Auto-generated by tools/generate_bunny_sprites.py — DO NOT EDIT MANUALLY. */",
        "#pragma once",
        "#include <stdint.h>",
        "",
        "#define BUNNY_SRC_SIZE 36",
        "#define BUNNY_FRAMES_PER_STATE 4",
        f"#define BUNNY_STATE_COUNT {len(EXPORT_STATES)}",
        f"#define BUNNY_PALETTE_SIZE {len(keys)}",
        "",
        "typedef enum {",
    ]
    for idx, st in enumerate(EXPORT_STATES):
        lines.append(f"    BUNNY_STATE_{st} = {idx},")
    lines.extend(
        [
            "} bunny_state_t;",
            "",
            f"static const uint16_t kBunnyPal565[{len(keys)}] = {{",
            "    " + ", ".join(f"0x{v:04X}" for v in pal565),
            "};",
            "",
            f"static const uint8_t kBunnyAlpha[{len(keys)}] = {{",
            "    " + ", ".join(str(a) for a in alpha),
            "};",
            "",
            "static const uint8_t kBunnyFrames[BUNNY_STATE_COUNT][BUNNY_FRAMES_PER_STATE][BUNNY_SRC_SIZE * BUNNY_SRC_SIZE] = {",
        ]
    )

    # Map RGBA back to palette index cleanly using draw_bunny_frame output
    rgba_to_idx: dict[tuple[int, int, int, int], int] = {(0, 0, 0, 0): 0}
    for k, i in key_to_idx.items():
        if PAL[k] is not None:
            rgba_to_idx[PAL[k]] = i

    for state in EXPORT_STATES:
        lines.append(f"    /* {state} */ {{")
        for f in range(4):
            img = draw_bunny_frame(state, f)
            px = img.load()
            vals = [rgba_to_idx[px[x, y]] for y in range(36) for x in range(36)]
            lines.append("        {")
            for row_start in range(0, len(vals), 36):
                row_vals = vals[row_start : row_start + 36]
                lines.append("            " + ",".join(str(v) for v in row_vals) + ",")
            lines.append("        },")
        lines.append("    },")

    lines.append("};")
    lines.append("")
    out_header.write_text("\n".join(lines), encoding="utf-8")
    print(f"Generated C header: {out_header} ({out_header.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
