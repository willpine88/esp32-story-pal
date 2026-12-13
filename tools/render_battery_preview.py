"""Render preview PNG of all Bé Thỏ v0.7.0 battery UI states (360x360 round).

Output:
  - tools/preview_battery_states.png : 2x4 showcase of:
      1. Home • Normal (82%)
      2. Home • Charging (64%)
      3. Home • Full (100%)
      4. Home • Low (<20%, 14%)
      5. Home • Critical (<8%, 6%, dimmed)
      6. Home • No Battery (USB only)
      7. Parent • Việc (Battery Strip)
      8. Parent • Máy (Big Battery Card)

Mirrors exact coordinates, palette, and pixel-art icons in firmware/main/ui.cpp.
Usage: python tools/render_battery_preview.py
"""

from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw

from generate_face_assets import FUR_DAY, FUR_EVENING, FUR_NIGHT, grid_to_img, load_font, make_part_grids
from render_touch_targets_preview import (
    BTN_CARROT,
    BTN_LAV,
    BTN_MINT,
    BTN_ROSE,
    BTN_SKY,
    C,
    CLOUD_BORDER,
    CREAM,
    F13,
    F15,
    F16,
    F20,
    INK,
    INK_DARK,
    INK_SOFT,
    ORANGE_TXT,
    PARENT_BG,
    PARENT_CARD,
    PARENT_CARD_BORDER,
    PARENT_CARD_SHADOW,
    PARENT_MUTED,
    PARENT_RING_TRACK,
    RING_CORAL,
    SAFE_R,
    SCR,
    Panel,
)

OUT_PNG = Path(__file__).resolve().parent / "preview_battery_states.png"
OUT_POWER_PNG = Path(__file__).resolve().parent / "preview_power_and_battery.png"
PARTS = make_part_grids()
CRIT_RED = (201, 58, 92)
MINT_TXT = (126, 223, 181)
SKY_TXT = (140, 204, 240)
PEACH_TXT = (245, 186, 134)


def draw_wallet_chin(p: Panel, carrots: int = 5, stars: str = "2/5") -> None:
    p.cloud_pill(0, 100, 134, 30, CLOUD_BORDER, radius=15)
    p.paste(grid_to_img(PARTS["CARROT"], 2), -47, 100)
    p.text_left(-33, 100, str(carrots), F16, INK)
    p.paste(grid_to_img(PARTS["STAR"], 2), 11, 100)
    p.text_left(25, 100, stars, F16, (166, 114, 22))


def draw_bat_pill(p: Panel, ico_name: str, text: str, border_col, txt_col) -> None:
    im = grid_to_img(PARTS[ico_name], 2)
    bb = p.d.textbbox((0, 0), text, font=F16)
    tw = bb[2] - bb[0]
    gap = 5
    pill_w = im.width + gap + tw + 18
    cy = -(SAFE_R - 36)  # -114
    p.cloud_pill(0, cy, pill_w, 26, border_col, radius=13)
    x0 = -(im.width + gap + tw) / 2
    p.paste(im, int(round(x0 + im.width / 2)), cy)
    p.text_left(x0 + im.width + gap, cy, text, F16, txt_col)


def render_home_state(
    *,
    ico_name: str,
    label: str,
    border_col,
    txt_col,
    eye: str = "OPEN",
    mouth: str = "SMILE",
    blush_alpha: float = 0.72,
    caption: str = "",
    crit_ring: bool = False,
    dim_alpha: float = 1.0,
) -> Image.Image:
    p = Panel(bg=FUR_DAY)
    p.face(eye=eye, mouth=mouth, blush_alpha=blush_alpha)
    draw_bat_pill(p, ico_name, label, border_col, txt_col)
    if caption:
        p.text(0, 70, caption, F15, INK_SOFT)
    draw_wallet_chin(p)
    p.page_dots(0, dark=False)
    if crit_ring:
        p.ring(RING_CORAL, 360, width=7)
    p.status_dot()
    img = p.finish()
    if dim_alpha < 0.99:
        # Simulate critical brightness reduction (28% backlight)
        dim_overlay = Image.new("RGBA", (SCR, SCR), (16, 14, 22, int(255 * (1.0 - dim_alpha))))
        mask = Image.new("L", (SCR, SCR), 0)
        ImageDraw.Draw(mask).ellipse([0, 0, SCR - 1, SCR - 1], fill=255)
        img = Image.composite(Image.alpha_composite(img, dim_overlay), img, mask)
    return img


def draw_parent_dock(p: Panel, active_tab: int) -> None:
    y = 86
    p.rect(-97, y - 18, 97, y + 24, PARENT_CARD_SHADOW, radius=21)
    p.rect(-97, y - 21, 97, y + 21, PARENT_CARD, radius=21, outline=PARENT_CARD_BORDER, width=2)
    names = ["Việc", "Ví", "Máy"]
    xs = [-62, 0, 62]
    for i, (nm, cx) in enumerate(zip(names, xs)):
        if i == active_tab:
            p.rect(cx - 30, y - 16, cx + 30, y + 16, BTN_CARROT[0], radius=16)
            p.text(cx, y, nm, F15, INK_DARK)
        else:
            p.text(cx, y, nm, F15, CREAM)


def render_parent_missions_with_battery() -> Image.Image:
    p = Panel(bg=PARENT_BG, ring_track=PARENT_RING_TRACK)
    p.text(0, -(SAFE_R - 36), "Phụ huynh • Việc", F16, BTN_CARROT[0])

    # Top battery strip right under header
    sy = -(SAFE_R - 66)  # -84
    p.rect(-96, sy - 14, 96, sy + 14, PARENT_CARD, radius=14, outline=BTN_MINT[1], width=2)
    im = grid_to_img(PARTS["ICO_BAT_CHG_3"], 2)
    strip_txt = "64% • 4.02V • Sạc"
    bb = p.d.textbbox((0, 0), strip_txt, font=F13)
    tw = bb[2] - bb[0]
    gap = 6
    x0 = -(im.width + gap + tw) / 2
    p.paste(im, int(round(x0 + im.width / 2)), sy)
    p.text_left(x0 + im.width + gap, sy, strip_txt, F13, MINT_TXT)

    # 2x2 mission launch grid
    tasks = [
        ("Ăn cơm", -61, -34, BTN_CARROT),
        ("Đánh răng", 61, -34, BTN_SKY),
        ("Dọn đồ chơi", -61, 26, BTN_MINT),
        ("Đi ngủ", 61, 26, BTN_LAV),
    ]
    for nm, gx, gy, st in tasks:
        p.plush_btn(gx, gy, 114, 50, st, radius=20, shadow_dy=3)
        p.text(gx, gy, nm, F15, INK_DARK)

    draw_parent_dock(p, 0)
    p.page_dots(1, dark=True)
    p.ring(PARENT_RING_TRACK, 0, width=7)
    p.status_dot()
    return p.finish()


def render_parent_system_big_battery() -> Image.Image:
    p = Panel(bg=PARENT_BG, ring_track=PARENT_RING_TRACK)
    p.text(0, -(SAFE_R - 36), "Phụ huynh • Máy", F16, BTN_CARROT[0])
    p.text(0, -(SAFE_R - 64), "Quẹt phải để về", F15, PARENT_MUTED)

    # Big battery card (236 x 54 at y = -40)
    cy = -40
    p.rect(-118, cy - 27, 118, cy + 27, PARENT_CARD, radius=18, outline=BTN_MINT[1], width=2)
    big_ico = grid_to_img(PARTS["ICO_BAT_CHG_3"], 3)  # 48x30
    p.paste(big_ico, -82, cy)
    p.text_left(-50, cy - 10, "64% • Đang sạc", F16, MINT_TXT)
    p.text_left(-50, cy + 11, "4.02V • +280mA • ~38p", F13, PARENT_MUTED)

    # System info lines
    p.text(0, 4, "v0.8.0 (OTA OK) • 11:35 Trưa\n192.168.88.239 (-45 dBm) • 90°", F13, CREAM)

    # OTA button
    p.plush_btn(0, 42, 188, 38, BTN_CARROT, radius=19, shadow_dy=3)
    p.text(0, 42, "Kiểm tra OTA", F16, INK_DARK)

    draw_parent_dock(p, 2)
    p.page_dots(1, dark=True)
    p.ring(PARENT_RING_TRACK, 0, width=7)
    p.status_dot()
    return p.finish()


def render_power_menu(*, hold_pct: int = 0) -> Image.Image:
    p = Panel(bg=FUR_EVENING)
    p.face(eye="HALF", mouth="YAWN", dy=-28, gaze_y=3, blush_alpha=0.58)
    p.text(0, -(SAFE_R - 36), "Nghỉ ngơi?", F20, INK)
    if hold_pct > 0:
        p.text(0, -(SAFE_R - 58), f"Đang giữ... {hold_pct}%", F15, CRIT_RED)
        p.ring(BTN_ROSE[1], int(360 * hold_pct / 100), width=10)
    else:
        p.text(0, -(SAFE_R - 58), "Giữ 1.5s để tắt nguồn", F15, INK_SOFT)

    # Left: Lavender bean = Ngủ
    p.plush_btn(-61, 60, 112, 64, BTN_LAV, radius=28)
    p.ico("ICO_MOON", -61, 47, scale=2)
    p.text(-61, 74, "Ngủ", F20, INK_DARK)

    # Right: Rose bean = Tắt nguồn
    p.plush_btn(61, 60, 112, 64, BTN_ROSE, radius=28)
    p.ico("ICO_POWER", 61, 47, scale=2)
    p.text(61, 74, "Tắt nguồn", F15, INK_DARK)

    # Bottom Quay lại pill
    p.cloud_pill(0, 116, 118, 30, CLOUD_BORDER, radius=15)
    p.text(0, 116, "Quay lại", F15, INK)
    p.status_dot()
    return p.finish()


def render_power_transition(caption: str, *, sad: bool = False) -> Image.Image:
    p = Panel(bg=FUR_NIGHT)
    p.face(eye="CLOSED", mouth="SOFT_SAD" if sad else "SMILE", blush_alpha=0.45)
    p.paste(grid_to_img(PARTS["ZZZ"], 3), 76, -80)
    p.text(0, 96, caption, F16, INK_SOFT)
    p.status_dot()
    return p.finish()


def main() -> None:
    tiles: list[tuple[str, Image.Image]] = [
        (
            "1. Normal (82% • 3.96V)",
            render_home_state(
                ico_name="ICO_BAT_FULL",
                label="82%",
                border_col=CLOUD_BORDER,
                txt_col=INK,
            ),
        ),
        (
            "2. Charging (64% • bolt anim)",
            render_home_state(
                ico_name="ICO_BAT_CHG_3",
                label="64%",
                border_col=BTN_MINT[1],
                txt_col=INK,
            ),
        ),
        (
            "3. Low (<20% • sleepy/hungry)",
            render_home_state(
                ico_name="ICO_BAT_LOW",
                label="14%",
                border_col=BTN_CARROT[1],
                txt_col=ORANGE_TXT,
                eye="HALF",
                mouth="SOFT_SAD",
                blush_alpha=0.55,
                caption="Thỏ hơi đói pin...",
            ),
        ),
        (
            "4. Critical (<8% • dim + guard)",
            render_home_state(
                ico_name="ICO_BAT_CRIT",
                label="6%",
                border_col=BTN_ROSE[1],
                txt_col=CRIT_RED,
                eye="SAD",
                mouth="SOFT_SAD",
                blush_alpha=0.45,
                caption="Cắm sạc cho Thỏ nhé!",
                crit_ring=True,
                dim_alpha=0.72,
            ),
        ),
        (
            "5. No Battery (USB only)",
            render_home_state(
                ico_name="ICO_USB_PLUG",
                label="USB",
                border_col=BTN_SKY[1],
                txt_col=INK_SOFT,
            ),
        ),
        (
            "6. Parent • Việc (Battery Strip)",
            render_parent_missions_with_battery(),
        ),
        (
            "7. Parent • Máy (Big Battery Card)",
            render_parent_system_big_battery(),
        ),
        (
            "8. Full (100% • charge done)",
            render_home_state(
                ico_name="ICO_BAT_FULL",
                label="100%",
                border_col=BTN_MINT[1],
                txt_col=INK,
            ),
        ),
        (
            "9. Swipe UP → Power Menu",
            render_power_menu(hold_pct=0),
        ),
        (
            "10. Hold 1.5s → Tắt nguồn",
            render_power_menu(hold_pct=65),
        ),
        (
            "11. Transition → Ngủ",
            render_power_transition("Thỏ đi ngủ đây..."),
        ),
        (
            "12. Transition → Tắt nguồn",
            render_power_transition("Tạm biệt bé nhé!"),
        ),
    ]

    cols, rows = 4, 3
    pad = 24
    title_h = 56
    cap_h = 34
    cell_w = SCR + pad
    cell_h = SCR + cap_h + pad
    sheet_w = cols * cell_w + pad
    sheet_h = title_h + rows * cell_h + pad

    sheet = Image.new("RGBA", (sheet_w, sheet_h), (20, 18, 28, 255))
    draw = ImageDraw.Draw(sheet)
    title_font = load_font(22, bold=True)
    cap_font = load_font(15, bold=True)

    header = "Bé Thỏ v0.8.0 — Power Menu & Battery UI States (360×360 Round, Safe R = 150 px)"
    hb = draw.textbbox((0, 0), header, font=title_font)
    draw.text(((sheet_w - (hb[2] - hb[0])) // 2, 16), header, font=title_font, fill=(255, 246, 232, 255))

    for idx, (caption, img) in enumerate(tiles):
        r, c = divmod(idx, cols)
        x = pad + c * cell_w
        y = title_h + r * cell_h
        sheet.alpha_composite(img, (x, y))
        cb = draw.textbbox((0, 0), caption, font=cap_font)
        cw = cb[2] - cb[0]
        draw.text((x + (SCR - cw) // 2, y + SCR + 8), caption, font=cap_font, fill=(224, 214, 236, 255))

    rgb = sheet.convert("RGB")
    rgb.save(OUT_PNG)
    rgb.save(OUT_POWER_PNG)
    print(f"Generated: {OUT_PNG} & {OUT_POWER_PNG} ({sheet_w}x{sheet_h})")


if __name__ == "__main__":
    main()
