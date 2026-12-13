"""Render a visual 0 deg vs 90 deg CW rotation comparison preview PNG for Bé Thỏ Story Pal.

Shows how the whole UI (Bunny Face + Parent screen) and visual swipe-left direction
rotate 90 deg clockwise on the physical Waveshare 1.85B round ST77916 panel so the
face sits upright when the board is mounted rotated inside the 3D-printed bunny shell.
"""

from __future__ import annotations

from pathlib import Path
from PIL import Image, ImageDraw

from generate_face_assets import (
    FUR_DAY,
    load_font,
    render_face_frame,
    render_parent_tile,
)

OUT_PATH = Path(__file__).resolve().parent / "preview_rotation_0_vs_90.png"


def _rotate_panel_cw(img: Image.Image, deg_cw: int) -> Image.Image:
    """Apply the exact same pixel mapping as ST77916 MADCTL CW rotation."""
    if deg_cw == 0:
        return img.copy()
    if deg_cw == 90:
        return img.transpose(Image.Transpose.ROTATE_270)  # PIL ROTATE_270 == 90 deg CW
    if deg_cw == 180:
        return img.transpose(Image.Transpose.ROTATE_180)
    if deg_cw == 270:
        return img.transpose(Image.Transpose.ROTATE_90)   # PIL ROTATE_90 == 270 deg CW
    raise ValueError(deg_cw)


def _draw_circle_mask(size: int) -> Image.Image:
    mask = Image.new("L", (size, size), 0)
    ImageDraw.Draw(mask).ellipse([2, 2, size - 3, size - 3], fill=255)
    return mask


def _draw_board_frame(
    canvas: Image.Image,
    cx: int,
    cy: int,
    screen_img: Image.Image,
    deg_cw: int,
    title: str,
    subtitle: str,
) -> None:
    draw = ImageDraw.Draw(canvas)
    size = 260
    r = size // 2

    # Subtle outer 3D-printed bezel + physical USB-C port indicator at native board bottom (6 o'clock)
    draw.ellipse(
        [cx - r - 12, cy - r - 12, cx + r + 12, cy + r + 12],
        fill=(34, 38, 68, 255),
        outline=(92, 102, 152, 255),
        width=2,
    )
    # Physical USB-C marker fixed on the PCB (always at native 6 o'clock of the board)
    usb_w, usb_h = 34, 10
    draw.rounded_rectangle(
        [cx - usb_w // 2, cy + r + 8, cx + usb_w // 2, cy + r + 8 + usb_h],
        radius=4,
        fill=(148, 163, 184, 255),
        outline=(226, 232, 240, 255),
        width=1,
    )
    f_usb = load_font(11, bold=True)
    usb_txt = "USB-C (gốc bo mạch)"
    ub = draw.textbbox((0, 0), usb_txt, font=f_usb)
    draw.text((cx - (ub[2] - ub[0]) // 2, cy + r + 22), usb_txt, fill=(148, 163, 184, 255), font=f_usb)

    # Rotate screen pixels by deg_cw and paste circularly
    rot_img = _rotate_panel_cw(screen_img, deg_cw).resize((size, size), Image.Resampling.LANCZOS)
    mask = _draw_circle_mask(size)
    canvas.paste(rot_img, (cx - r, cy - r), mask)

    # Draw "TOP" upright arrow (points toward the bunny's ears / visual up)
    f_badge = load_font(12, bold=True)
    if deg_cw == 0:
        # Visual UP is 12 o'clock
        draw.line([(cx, cy - r - 18), (cx, cy - r - 38)], fill=(110, 231, 183, 255), width=3)
        draw.polygon([(cx, cy - r - 44), (cx - 6, cy - r - 34), (cx + 6, cy - r - 34)], fill=(110, 231, 183, 255))
        t_up = "TRÊN (12h)"
        b_up = draw.textbbox((0, 0), t_up, font=f_badge)
        draw.text((cx - (b_up[2] - b_up[0]) // 2, cy - r - 62), t_up, fill=(110, 231, 183, 255), font=f_badge)

        # Swipe-left arrow (right -> left across lower bezel)
        ax1, ax2, ay = cx + 52, cx - 52, cy + r - 34
        draw.line([(ax1, ay), (ax2, ay)], fill=(255, 180, 123, 255), width=3)
        draw.polygon([(ax2 - 6, ay), (ax2 + 4, ay - 5), (ax2 + 4, ay + 5)], fill=(255, 180, 123, 255))
    elif deg_cw == 90:
        # Visual UP is 3 o'clock (90 deg CW!)
        draw.line([(cx + r + 18, cy), (cx + r + 38, cy)], fill=(110, 231, 183, 255), width=3)
        draw.polygon([(cx + r + 44, cy), (cx + r + 34, cy - 6), (cx + r + 34, cy + 6)], fill=(110, 231, 183, 255))
        t_up = "TRÊN (3h)"
        b_up = draw.textbbox((0, 0), t_up, font=f_badge)
        draw.text((cx + r + 14, cy - 26), t_up, fill=(110, 231, 183, 255), font=f_badge)

        # Visual swipe-left is physical bottom -> top along 9 o'clock chin
        ay1, ay2, ax = cy + 52, cy - 52, cx - r + 34
        draw.line([(ax, ay1), (ax, ay2)], fill=(255, 180, 123, 255), width=3)
        draw.polygon([(ax, ay2 - 6), (ax - 5, ay2 + 4), (ax + 5, ay2 + 4)], fill=(255, 180, 123, 255))

    # Labels below
    f_t = load_font(16, bold=True)
    f_s = load_font(13, bold=False)
    bt = draw.textbbox((0, 0), title, font=f_t)
    bs = draw.textbbox((0, 0), subtitle, font=f_s)
    draw.text((cx - (bt[2] - bt[0]) // 2, cy + r + 44), title, fill=(255, 247, 237, 255), font=f_t)
    draw.text((cx - (bs[2] - bs[0]) // 2, cy + r + 66), subtitle, fill=(165, 180, 252, 255), font=f_s)


def main() -> None:
    face_img = render_face_frame(
        eye="OPEN",
        mouth="SMILE",
        fur=FUR_DAY,
        show_wallet=(5, 2),
        show_dots=True,
        show_safe_guide=True,
    )
    parent_img = render_parent_tile(safe_r=150)

    w, h = 1140, 1000
    canvas = Image.new("RGBA", (w, h), (18, 21, 42, 255))
    draw = ImageDraw.Draw(canvas)

    f_hdr = load_font(24, bold=True)
    f_sub = load_font(14, bold=False)
    hdr = "ESP32 Story Pal v0.5.1 — Xoay Màn Hình ST77916 + Cảm Ứng CST816S (0° vs 90° CW)"
    sub = (
        "Mặc định 90° theo chiều kim đồng hồ (MADCTL MV|MX=0x60) • Đổi trực tiếp 0°/90°/180°/270° từ Web Phụ Huynh "
        "• Giữ nguyên 25 FPS • Quẹt trái & hướng mắt khớp 1:1"
    )
    bh = draw.textbbox((0, 0), hdr, font=f_hdr)
    bs = draw.textbbox((0, 0), sub, font=f_sub)
    draw.text(((w - (bh[2] - bh[0])) // 2, 20), hdr, fill=(255, 247, 237, 255), font=f_hdr)
    draw.text(((w - (bs[2] - bs[0])) // 2, 54), sub, fill=(165, 180, 252, 255), font=f_sub)

    # Row 1: Bunny Face (0 deg vs 90 deg CW)
    _draw_board_frame(
        canvas, 290, 295, face_img, 0,
        "Mặt Bé Thỏ — 0° (gốc)",
        "swap_xy=0, mirror_x=0, mirror_y=0 • Quẹt trái: phải -> trái",
    )
    _draw_board_frame(
        canvas, 820, 295, face_img, 90,
        "Mặt Bé Thỏ — 90° CW (mặc định mới)",
        "swap_xy=1, mirror_x=1, mirror_y=0 • Quẹt trái: 6h -> 12h",
    )

    # Row 2: Parent Menu (0 deg vs 90 deg CW)
    _draw_board_frame(
        canvas, 290, 735, parent_img, 0,
        "Menu Bố Mẹ — 0° (gốc)",
        "Toàn bộ UI, vòng giữ 1.5s & nút bấm giữ nguyên tọa độ",
    )
    _draw_board_frame(
        canvas, 820, 735, parent_img, 90,
        "Menu Bố Mẹ — 90° CW (mặc định mới)",
        "Cảm ứng CST816S đảo trục đồng bộ • Quẹt phải để quay về",
    )

    # Legend pill at bottom
    f_leg = load_font(13, bold=True)
    leg = "Mũi tên xanh: Hướng TRÊN (tai Thỏ)   |   Mũi tên cam: Hướng Quẹt trái mở Menu Bố Mẹ (đã xoay khớp cảm ứng)"
    bl = draw.textbbox((0, 0), leg, font=f_leg)
    draw.text(((w - (bl[2] - bl[0])) // 2, h - 32), leg, fill=(253, 230, 138, 255), font=f_leg)

    canvas.convert("RGB").save(OUT_PATH, "PNG")
    print(f"Saved {OUT_PATH} ({w}x{h})")


if __name__ == "__main__":
    main()
