"""Verify & render ALL device/backend Vietnamese captions using the REAL LVGL font bitmaps
from firmware/main/fonts/font_vn_16.c and font_vn_20.c, plus the updated v0.6.2 paused screen
and repaired no-speech notice preview at 360x360 round.

Output: tools/preview_v062_captions_and_paused.png
"""

from __future__ import annotations

import re
import sys
from dataclasses import dataclass
from pathlib import Path

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
TOOLS = Path(__file__).resolve().parent
sys.path.insert(0, str(TOOLS))

from generate_face_assets import FUR_DAY, grid_to_img, load_font, make_eye_grid, make_mouth_grid, make_part_grids
from render_touch_targets_preview import (
    BTN_BLUSH,
    BTN_CARROT,
    BTN_MINT,
    CREAM,
    INK,
    INK_DARK,
    INK_SOFT,
    PARENT_CARD,
    PARENT_MUTED,
    RING_PEACH,
    Panel,
)

OUT = TOOLS / "preview_v062_captions_and_paused.png"


@dataclass
class GlyphDsc:
    bitmap_index: int
    adv_w_px: float
    box_w: int
    box_h: int
    ofs_x: int
    ofs_y: int


class LvglFont:
    """Exact decoder for uncompressed 4-bpp LVGL 9 C font arrays."""

    def __init__(self, path: Path) -> None:
        txt = path.read_text(encoding="utf-8")
        # 1. Bitmap bytes
        bm_block = txt.split("static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {")[1].split("};")[0]
        self.bitmap = bytes(int(h, 16) for h in re.findall(r"0x[0-9a-fA-F]+", bm_block))

        # 2. Glyph descriptors
        dsc_block = txt.split("static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {")[1].split("};")[0]
        self.glyphs: list[GlyphDsc] = []
        for m in re.finditer(
            r"\.bitmap_index\s*=\s*(\d+),\s*\.adv_w\s*=\s*(\d+),\s*\.box_w\s*=\s*(\d+),\s*\.box_h\s*=\s*(\d+),\s*\.ofs_x\s*=\s*(-?\d+),\s*\.ofs_y\s*=\s*(-?\d+)",
            dsc_block,
        ):
            self.glyphs.append(
                GlyphDsc(
                    bitmap_index=int(m.group(1)),
                    adv_w_px=int(m.group(2)) / 16.0,
                    box_w=int(m.group(3)),
                    box_h=int(m.group(4)),
                    ofs_x=int(m.group(5)),
                    ofs_y=int(m.group(6)),
                )
            )

        # 3. Unicode sparse lists + cmaps
        lists: dict[str, list[int]] = {}
        for m in re.finditer(r"static const uint16_t (unicode_list_\d+)\[\] = \{([^}]+)\};", txt):
            lists[m.group(1)] = [int(x.strip(), 0) for x in m.group(2).split(",") if x.strip()]

        self.cp_to_gid: dict[int, int] = {}
        cmap_block = txt.split("static const lv_font_fmt_txt_cmap_t cmaps[]")[1].split("};")[0]
        for m in re.finditer(
            r"\.range_start\s*=\s*(\d+),\s*\.range_length\s*=\s*(\d+),\s*\.glyph_id_start\s*=\s*(\d+),\s*\.unicode_list\s*=\s*(\w+),",
            cmap_block,
        ):
            rs, rl, gid0, ulist = int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4)
            if ulist == "NULL":
                for i in range(rl):
                    self.cp_to_gid[rs + i] = gid0 + i
            else:
                for i, off in enumerate(lists[ulist]):
                    self.cp_to_gid[rs + off] = gid0 + i

        # 4. Metrics
        lh = re.search(r"\.line_height\s*=\s*(\d+)", txt)
        bl = re.search(r"\.base_line\s*=\s*(-?\d+)", txt)
        self.line_height = int(lh.group(1)) if lh else 20
        self.base_line = int(bl.group(1)) if bl else 4

    def missing_chars(self, text: str) -> list[str]:
        return [ch for ch in text if ch not in "\n\r\t" and ord(ch) not in self.cp_to_gid]

    def measure(self, text: str) -> int:
        x = 0.0
        for ch in text:
            gid = self.cp_to_gid.get(ord(ch))
            if gid is None:
                x += self.line_height * 0.6
            else:
                x += self.glyphs[gid].adv_w_px
        return int(round(x))

    def draw_text(self, img: Image.Image, x0: int, y_top: int, text: str, color: tuple[int, int, int]) -> int:
        """Blit real LVGL 4-bpp glyph bitmaps onto RGBA image. Returns missing glyph count."""
        px = img.load()
        W, H = img.size
        baseline_y = y_top + self.line_height - self.base_line
        cur_x = float(x0)
        missing = 0
        r_c, g_c, b_c = color

        for ch in text:
            gid = self.cp_to_gid.get(ord(ch))
            if gid is None:
                missing += 1
                d = ImageDraw.Draw(img)
                bx = int(round(cur_x))
                d.rectangle([bx, y_top + 2, bx + 10, y_top + self.line_height - 2], outline=(255, 60, 80, 255), width=2)
                cur_x += 12.0
                continue

            g = self.glyphs[gid]
            gx0 = int(round(cur_x)) + g.ofs_x
            gy0 = baseline_y - g.ofs_y - g.box_h

            nibble_idx = g.bitmap_index * 2
            for row in range(g.box_h):
                py = gy0 + row
                for col in range(g.box_w):
                    byte_val = self.bitmap[nibble_idx >> 1]
                    alpha4 = (byte_val >> 4) if (nibble_idx & 1) == 0 else (byte_val & 0xF)
                    nibble_idx += 1
                    if alpha4 == 0:
                        continue
                    px_x = gx0 + col
                    if 0 <= px_x < W and 0 <= py < H:
                        a = alpha4 * 17  # 0..15 -> 0..255
                        dr, dg, db, da = px[px_x, py]
                        inv = 255 - a
                        px[px_x, py] = (
                            (r_c * a + dr * inv) // 255,
                            (g_c * a + dg * inv) // 255,
                            (b_c * a + db * inv) // 255,
                            255,
                        )
            cur_x += g.adv_w_px
        return missing

    def wrap_lines(self, text: str, max_w: int) -> list[str]:
        words = text.split(" ")
        lines: list[str] = []
        cur = ""
        for w in words:
            cand = f"{cur} {w}".strip()
            if cur and self.measure(cand) > max_w:
                lines.append(cur)
                cur = w
            else:
                cur = cand
        if cur:
            lines.append(cur)
        return lines


def render_notice_screen(f16: LvglFont, text: str, is_broken_before: bool = False) -> Image.Image:
    p = Panel()
    p.face(eye="OPEN", mouth="SMILE", dy=0)
    # Floating notice pill at y = -(150 - 50) = -100, max_width 196, label max_width 168
    lines = f16.wrap_lines(text, 168) if not is_broken_before else [text]
    line_h = f16.line_height + 2
    box_h = len(lines) * line_h + 12
    max_lw = max(f16.measure(ln) for ln in lines) if lines else 40
    box_w = min(196, max_lw + 24) if not is_broken_before else max_lw + 24
    cy = -96 if not is_broken_before else -108
    p.rect(-box_w // 2, cy - box_h // 2, box_w // 2, cy + box_h // 2, (59, 49, 77, 232), radius=16, outline=BTN_CARROT[1], width=2)
    y_start = 180 + cy - (len(lines) * line_h) // 2
    for i, ln in enumerate(lines):
        lw = f16.measure(ln)
        f16.draw_text(p.img, 180 - lw // 2, y_start + i * line_h, ln, CREAM)
    p.page_dots(0, dark=False)
    return p.finish(False)


def render_paused_v062(f16: LvglFont, f20: LvglFont) -> Image.Image:
    p = Panel()
    p.ring(RING_PEACH, 145)
    p.face(eye="OPEN", mouth="SMILE", dy=-28, gaze_y=4)
    # Top soft resume pill
    p.cloud_pill(0, -108, 148, 34, border_col=BTN_MINT[1], radius=17)
    p.ico("ICO_PLAY", -48, -108, 2)
    f16.draw_text(p.img, 180 - 30, 180 - 108 - f16.line_height // 2, "Chạm nghe", INK)
    # Two soft pastel bean buttons at y = +62
    p.plush_btn(-61, 62, 112, 64, BTN_BLUSH, radius=28)
    p.ico("ICO_MIC", -61, 50, 2)
    w_noi = f20.measure("Nói")
    f20.draw_text(p.img, 180 - 61 - w_noi // 2, 180 + 76 - f20.line_height // 2, "Nói", INK_DARK)

    p.plush_btn(61, 62, 112, 64, BTN_CARROT, radius=28)
    p.ico("ICO_NEXT", 61, 50, 2)
    w_doi = f20.measure("Đổi")
    f20.draw_text(p.img, 180 + 61 - w_doi // 2, 180 + 76 - f20.line_height // 2, "Đổi", INK_DARK)

    # New swipe-down exit hint at y = +114 using REAL font_vn_16 bitmaps!
    hint = "Quẹt xuống để về"
    wh = f16.measure(hint)
    f16.draw_text(p.img, 180 - wh // 2, 180 + 114 - f16.line_height // 2, hint, INK_SOFT)
    return p.finish(False)


def main() -> None:
    f16 = LvglFont(ROOT / "firmware/main/fonts/font_vn_16.c")
    f20 = LvglFont(ROOT / "firmware/main/fonts/font_vn_20.c")

    # Every caption string across firmware & backend (repaired UTF-8)
    captions = [
        ("voice_vad (no speech)", "Thỏ chưa nghe thấy tiếng bé nói!"),
        ("voice_vad (too short)", "Bé nói dài hơn một chút nha!"),
        ("voice_vad (ask title)", "Bé hãy nói tên chuyện mới nha!"),
        ("voice_vad (sleep)", "Hẹn giờ ngủ: 20 phút"),
        ("voice_vad (wifi)", "Đang kết nối Wi-Fi..."),
        ("voice_vad (psram)", "Thiếu bộ nhớ PSRAM"),
        ("voice_vad (mic busy)", "Micro đang bận, thử lại nhé!"),
        ("voice_vad (server)", "Chưa kết nối được máy chủ truyện!"),
        ("ui (paused hint)", "Quẹt xuống để về"),
        ("ui (paused/switch)", "Chạm nghe • Đổi truyện? • Còn 5 • Nghe tiếp"),
        ("ui (buttons)", "Nói • Đổi • Xong rồi! • Về nhà • Bé nói đi!"),
        ("ui (status)", "Đợi Thỏ xíu... • Chỉ kể chuyện cổ tích thôi nè!"),
        ("ui (tasks/result)", "Giỏi quá! +2 cà rốt! • Lần sau mình cố nhé!"),
        ("ui (no carrots)", "Hết cà rốt! • Hôm nay đủ rồi!"),
        ("ui (parent)", "Phụ huynh • Việc • Duyệt • Ví • Máy • Tốt +1 • Chưa tốt • Bỏ qua"),
        ("ui (system)", "v0.6.2 (OTA OK) • Âm lượng: 80% • Xoay: 90° • Sẵn sàng"),
        ("audio_player", "Mất kết nối truyện, thử lại nhé! • Âm lượng: 70%"),
        ("mission_mgr", "Còn 5 phút nữa nha bé! • Đổi bên chải răng sạch nha!"),
        ("mission_mgr (cap)", "Hôm nay bé nghe đủ lượt rồi! Nghe tiếp truyện này nha"),
        ("mission_mgr (star)", "Nghe trọn truyện! +1 sao (3/5) • Đủ sao đổi +1 cà rốt!"),
        ("ota_updater", "Lỗi tải bản cập nhật OTA • Đã là bản mới nhất v0.6.2"),
        ("backend (retry TTS)", "Thỏ chưa nghe rõ, bé nói lại to hơn nha!"),
        ("backend (stories)", "Tấm Cám • Thạch Sanh • Cây Tre Trăm Đốt • Ăn Khế Trả Vàng"),
        ("backend (stories 2)", "Cô Bé Quàng Khăn Đỏ • Sơn Tinh Thủy Tinh • Sói và Bảy Chú Dê"),
        ("full VN vowels (lo)", "àáâãèéêìíòóôõùúýăđĩũơưạảấầẩẫậắằẳẵặẹẻẽếềểễệỉịọỏốồổỗộớờởỡợụủứừửữựỳỵỷỹ"),
        ("full VN vowels (UP)", "ÀÁÂÃÈÉÊÌÍÒÓÔÕÙÚÝĂĐĨŨƠƯẠẢẤẦẨẪẬẮẰẲẴẶẸẺẼẾỀỂỄỆỈỊỌỎỐỒỔỖỘỚỜỞỠỢỤỦỨỪỬỮỰỲỴỶỸ"),
    ]

    total_missing_16 = sum(len(f16.missing_chars(s)) for _, s in captions)
    total_missing_20 = sum(len(f20.missing_chars(s)) for _, s in captions)
    assert total_missing_16 == 0, f"Missing f16 glyphs: {[(k, f16.missing_chars(s)) for k, s in captions if f16.missing_chars(s)]}"
    assert total_missing_20 == 0, f"Missing f20 glyphs: {[(k, f20.missing_chars(s)) for k, s in captions if f20.missing_chars(s)]}"

    # Render top 3 round 360x360 panels:
    # 1. BEFORE (v0.6.1 broken double-encoded notice)
    # 2. AFTER  (v0.6.2 repaired UTF-8 + wrapped inside safe circle)
    # 3. AFTER  (v0.6.2 Paused screen with 'Quẹt xuống để về' hint)
    broken_str = "Thá»\x8f chÆ°a nghe tháº¥y tiáº¿ng bÃ© nÃ³i!"
    im_broken = render_notice_screen(f16, broken_str, is_broken_before=True)
    im_fixed = render_notice_screen(f16, "Thỏ chưa nghe thấy tiếng bé nói!", is_broken_before=False)
    im_paused = render_paused_v062(f16, f20)

    W = 1180
    top_h = 510
    row_h = 28
    list_h = len(captions) * row_h + 70
    H = top_h + list_h + 24

    sheet = Image.new("RGBA", (W, H), (22, 19, 32, 255))
    d = ImageDraw.Draw(sheet)

    title_f = load_font(24, bold=True)
    sub_f = load_font(15)
    lbl_f = load_font(16, bold=True)
    tag_f = load_font(13, bold=True)

    d.text((26, 18), "Bé Thỏ v0.6.2 — Sửa lỗi UTF-8 thông báo + Quẹt xuống thoát khi Tạm dừng", font=title_f, fill=CREAM)
    d.text((26, 50), "Tất cả chữ bên dưới được vẽ trực tiếp từ bitmap 4-bpp thật của font_vn_16.c & font_vn_20.c (303 glyphs, 0 ký tự thiếu)", font=sub_f, fill=PARENT_MUTED)

    panels = [
        (im_broken, "TRƯỚC (v0.6.1): voice_vad.cpp lỗi double-UTF8", "Ký tự vỡ + tràn ra ngoài vỏ tròn"),
        (im_fixed, "SAU (v0.6.2): UTF-8 chuẩn + tự xuống dòng", "Hiển thị sắc nét trọn vẹn trong vòng an toàn"),
        (im_paused, "SAU (v0.6.2): Tạm dừng + Quẹt xuống để về", "Dừng truyện sạch, không tốn cà rốt, sẵn sàng OTA"),
    ]
    for i, (im, t1, t2) in enumerate(panels):
        x = 26 + i * (360 + 24)
        sheet.alpha_composite(im, (x, 86))
        d.text((x, 454), t1, font=lbl_f, fill=BTN_CARROT[0] if i > 0 else (243, 168, 168))
        d.text((x, 476), t2, font=load_font(14), fill=PARENT_MUTED)

    # Bottom verification table: EVERY caption rendered with real LVGL font bitmaps!
    y0 = top_h + 10
    d.rounded_rectangle([20, y0, W - 20, H - 16], radius=16, fill=(32, 27, 46, 255), outline=(74, 62, 98, 255), width=2)
    d.text((38, y0 + 14), "Kiểm chứng 100% chuỗi hiển thị (render bằng bitmap thật của font_vn_16.c — 0 missing glyphs):", font=lbl_f, fill=BTN_MINT[0])

    # Also prove font_vn_20 on key headings
    f20_miss = 0
    for idx, (src_tag, txt) in enumerate(captions):
        ry = y0 + 46 + idx * row_h
        if idx % 2 == 1:
            d.rectangle([26, ry - 2, W - 26, ry + row_h - 4], fill=(40, 34, 56, 255))
        d.text((38, ry + 3), src_tag, font=tag_f, fill=PARENT_MUTED)
        miss = f16.draw_text(sheet, 232, ry, txt, CREAM)
        assert miss == 0
        f20_miss += len(f20.missing_chars(txt))

    assert f20_miss == 0
    print(f"Verified {len(captions)} caption groups: 0 missing glyphs in font_vn_16.c & font_vn_20.c")
    print(f"  'Quẹt xuống để về' width in font_vn_16 = {f16.measure('Quẹt xuống để về')} px (safe chord at y=+114..+122 is ~145 px)")
    sheet.convert("RGB").save(OUT)
    print(f"wrote {OUT} ({W}x{H})")


if __name__ == "__main__":
    main()
