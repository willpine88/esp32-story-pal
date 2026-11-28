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
}

STATE_LABELS = [
    ("IDLE", "1. IDLE — Sẵn sàng kể chuyện"),
    ("LISTENING", "2. LISTENING — Thỏ đang nghe"),
    ("THINKING", "3. THINKING — Đang tìm chuyện"),
    ("PLAYING", "4. PLAYING — Đang kể chuyện"),
    ("REJECT", "5. REJECT — Từ chối dịu dàng"),
    ("SLEEP", "6. SLEEP — Chúc bé ngủ ngon"),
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
        # Floating Zzz clearly separated at top-right
        z_shift = frame % 3
        zx, zy = 27, 8 - z_shift
        for dx, dy_z in ((0, 0), (1, 0), (2, 0), (1, 1), (0, 2), (1, 2), (2, 2)):
            put(g, zx + dx, zy + dy_z, "k")
        if frame >= 1:
            for dx, dy_z in ((0, 0), (1, 0), (0, 1), (1, 1)):
                put(g, 31 + dx, 4 - (z_shift // 2) + dy_z, "v")

    img = Image.new("RGBA", (36, 36), (0, 0, 0, 0))
    px = img.load()
    for y in range(36):
        for x in range(36):
            color = PAL.get(g[y][x])
            if color is not None:
                px[x, y] = color
    return img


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

    # Caption
    font = None
    for candidate in (
        r"C:\Windows\Fonts\segoeui.ttf",
        r"C:\Windows\Fonts\arial.ttf",
    ):
        if Path(candidate).is_file():
            font = ImageFont.truetype(candidate, 15)
            break
    if font is None:
        font = ImageFont.load_default()

    bbox = draw.textbbox((0, 0), label, font=font)
    tw = bbox[2] - bbox[0]
    draw.text(((tile_size - tw) // 2, tile_size + 8), label, fill=(255, 247, 237, 255), font=font)
    return tile


def main() -> None:
    tile_w, tile_h = 260, 300
    cols, rows = 3, 2
    margin = 20
    header_h = 56
    sheet_w = cols * tile_w + (cols + 1) * margin
    sheet_h = header_h + rows * tile_h + (rows + 1) * margin

    sheet = Image.new("RGBA", (sheet_w, sheet_h), (14, 16, 34, 255))
    draw = ImageDraw.Draw(sheet)

    title_font = None
    for candidate in (
        r"C:\Windows\Fonts\segoeuib.ttf",
        r"C:\Windows\Fonts\arialbd.ttf",
    ):
        if Path(candidate).is_file():
            title_font = ImageFont.truetype(candidate, 24)
            break
    if title_font is None:
        title_font = ImageFont.load_default()

    title_text = "Bé Thỏ Pixel Art — 6 Trạng Thái ESP32 Story Pal (M3 Preview)"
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
        "#define BUNNY_STATE_COUNT 6",
        f"#define BUNNY_PALETTE_SIZE {len(keys)}",
        "",
        "typedef enum {",
        "    BUNNY_STATE_IDLE = 0,",
        "    BUNNY_STATE_LISTENING = 1,",
        "    BUNNY_STATE_THINKING = 2,",
        "    BUNNY_STATE_PLAYING = 3,",
        "    BUNNY_STATE_REJECT = 4,",
        "    BUNNY_STATE_SLEEP = 5,",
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

    # Map RGBA back to palette index cleanly using draw_bunny_frame output
    rgba_to_idx: dict[tuple[int, int, int, int], int] = {(0, 0, 0, 0): 0}
    for k, i in key_to_idx.items():
        if PAL[k] is not None:
            rgba_to_idx[PAL[k]] = i

    for state, _ in STATE_LABELS:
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
