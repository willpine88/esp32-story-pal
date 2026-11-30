/* SPDX-License-Identifier: Apache-2.0
 * Round 360x360 LVGL 9 UI: Full-Screen Animated Pixel-Art Bé Thỏ Face (v0.5.0).
 * The LCD sits inside a 3D-printed bunny head (physical ears/body), so the screen IS the face:
 *   - 25 fps procedural face animation: random blinks, glances, touch-follow eyes, nose twitch,
 *     real-time PCM audio lip-flap, glowing blush cheeks, and per-state expressions.
 *   - All critical features stay inside CONFIG_STORY_PAL_FACE_SAFE_RADIUS (default 150 px = Ø300 px).
 *   - Horizontal swipe left opens the normal Parent UI (swipe right to return) with page dots
 *     and configurable 1.5 s press-and-hold filling ring on sensitive parent actions.
 *   - v0.6 big touch targets: during a story the whole face is the control surface
 *     (tap = pause/resume, long press = talk, swipe left/right = next/previous story,
 *     swipe up/down = volume). Child choices are at most 2 big half-moon segments that run
 *     to the screen edge (paused: Nói | Đổi, switch confirm: Đổi | Nghe tiếp, task: Xong rồi!). */
#include "ui.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_state.h"
#include "assets/face_sprites.h"
#include "audio_hw.h"
#include "audio_player.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "mission_mgr.h"
#include "nvs.h"
#include "ota_updater.h"
#include "sdkconfig.h"
#include "sleep_policy.h"
#include "time_of_day.h"
#include "voice_vad.h"

LV_FONT_DECLARE(font_vn_16);
LV_FONT_DECLARE(font_vn_20);

static const char *TAG = "ui";

namespace {

constexpr int kScreen = 360;
constexpr int kCenter = kScreen / 2;
constexpr int kSafeR = CONFIG_STORY_PAL_FACE_SAFE_RADIUS; /* default 150 px (Ø300 px) */
constexpr int kBrightNormal = 88;
constexpr int kBrightDimPlay = 22;
constexpr int64_t kAutoDimAfterUs = 25LL * 1000000LL;
constexpr int kSwipeMinDx = 54;
constexpr int kSwipeSuppressDx = 28;
constexpr int64_t kSwipeSuppressUs = 380000LL;

/* Touch-target geometry (px, relative to screen centre). The panel is ~7.3 px/mm, so a
 * 22 mm child target is ~160 px. Action segments are drawn as rectangles that run to the
 * physical screen edge: the round panel + the shell clip them into half-moon shapes, and
 * the part hidden under the shell still accepts touches if a finger reaches it. */
constexpr int kSegGap = 6;                 /* gap between left/right halves */
constexpr int kSplitTop = 22;              /* paused / switch-confirm halves start here */
constexpr int kBottomSegTop = 38;          /* single full-width bottom action ("Xong rồi!") */
constexpr int kCompactEyeY = -36;          /* eyes move up while halves are shown */
constexpr int kTaskFaceDy = -24;           /* face shifts up when a bottom action is shown */
constexpr int kParentTabTop = 66;          /* parent screen bottom tab band */
constexpr int64_t kTapDebounceUs = 350000LL;
constexpr int64_t kListenTapGuardUs = 700000LL; /* ignore the bounce of the tap that started listening */
constexpr int64_t kModalArmUs = 600000LL;  /* new confirm buttons ignore taps for 0.6 s */
constexpr int64_t kTaskDoneArmUs = 1000000LL;
constexpr int64_t kFlashUs = 750000LL;
constexpr int64_t kHintUs = 6500000LL;
constexpr int kHintTimes = 5;              /* show the gesture hint on the first 5 story starts */
constexpr uint16_t kLongPressMs = 650;

/* Warm fur colors for child-facing face screens */
constexpr uint32_t kFurDayHex = 0xFFF6E8;
constexpr uint32_t kFurEveningHex = 0xF8EAD8;
constexpr uint32_t kFurNightHex = 0xE8DCCE;
constexpr uint32_t kDarkParentHex = 0x1D2144;

/* UI Palette */
const lv_color_t C_BG_DARK = lv_color_hex(0x1A1D3A);
const lv_color_t C_CARD = lv_color_hex(0x262B52);
const lv_color_t C_CARD_SOFT = lv_color_hex(0x313766);
const lv_color_t C_FUR_PILL = lv_color_hex(0xF4E4D0);
const lv_color_t C_FUR_BORDER = lv_color_hex(0xE4C6AA);
const lv_color_t C_INK = lv_color_hex(0x3E2C3A);
const lv_color_t C_INK_SOFT = lv_color_hex(0x6E535E);
const lv_color_t C_PEACH = lv_color_hex(0xFFB47B);
const lv_color_t C_ORANGE = lv_color_hex(0xD96B38);
const lv_color_t C_PINK = lv_color_hex(0xF9A8D4);
const lv_color_t C_MINT = lv_color_hex(0x6EE7B7);
const lv_color_t C_SKY = lv_color_hex(0x7DD3FC);
const lv_color_t C_LAVENDER = lv_color_hex(0xBAA6FA);
const lv_color_t C_CORAL = lv_color_hex(0xFCA5A5);
const lv_color_t C_GOLD = lv_color_hex(0xFFCC34);
const lv_color_t C_GOLD_INK = lv_color_hex(0xA67216);
const lv_color_t C_CREAM = lv_color_hex(0xFFF7ED);
const lv_color_t C_MUTED = lv_color_hex(0xA5B4FC);

lv_font_t f16;
lv_font_t f20;

/* PSRAM-backed modular pixel-art face bitmaps (< 190 KB total PSRAM!) */
lv_image_dsc_t s_eyes_dsc[FACE_EYE_COUNT];
lv_image_dsc_t s_mouths_dsc[FACE_MOUTH_COUNT];
lv_image_dsc_t s_nose_dsc;
lv_image_dsc_t s_blush_dsc;
lv_image_dsc_t s_whisker_dsc;
lv_image_dsc_t s_carrot_sm_dsc;  /* 24x24 wallet icon */
lv_image_dsc_t s_carrot_lg_dsc;  /* 36x36 eating prop */
lv_image_dsc_t s_star_sm_dsc;    /* 24x24 wallet icon */
lv_image_dsc_t s_brush_dsc;
lv_image_dsc_t s_zzz_dsc;
lv_image_dsc_t s_sparkle_lg_dsc;
lv_image_dsc_t s_sparkle_sm_dsc;
bool s_assets_ready = false;

/* Shared outer ring (diameter = 2 * kSafeR) + connectivity dot + notice pill */
lv_obj_t *s_ring_arc = nullptr;
lv_obj_t *s_status_dot = nullptr;
lv_obj_t *s_notice_pill = nullptr;
lv_obj_t *s_notice_lbl = nullptr;

/* Top-level layers */
lv_obj_t *s_face_layer = nullptr;
lv_obj_t *s_view_parent = nullptr;
lv_obj_t *s_view_ota = nullptr;

/* Modular Face Parts */
lv_obj_t *s_blush_l = nullptr;
lv_obj_t *s_blush_r = nullptr;
lv_obj_t *s_whisk_l = nullptr;
lv_obj_t *s_whisk_r = nullptr;
lv_obj_t *s_eye_l = nullptr;
lv_obj_t *s_eye_r = nullptr;
lv_obj_t *s_nose = nullptr;
lv_obj_t *s_mouth = nullptr;

/* Face State Props */
lv_obj_t *s_prop_zzz = nullptr;
lv_obj_t *s_prop_dots[3] = {};
lv_obj_t *s_prop_eat_carrot = nullptr;
lv_obj_t *s_prop_brush = nullptr;
lv_obj_t *s_prop_sparkles[5] = {};

/* Minimal Chin UI on Face */
lv_obj_t *s_chin_wallet = nullptr;
lv_obj_t *s_wallet_carrots_lbl = nullptr;
lv_obj_t *s_wallet_stars_lbl = nullptr;
lv_obj_t *s_chin_timer = nullptr;
lv_obj_t *s_chin_done_btn = nullptr;
lv_obj_t *s_chin_caption = nullptr;
lv_obj_t *s_face_dots = nullptr;

/* v0.6 big-target child UI: whole-face gestures + half-circle action segments */
lv_obj_t *s_top_caption = nullptr;   /* one short line above the eyes (NO_CARROTS) */
lv_obj_t *s_home_seg = nullptr;      /* NO_CARROTS: full-width bottom "Về màn chính" */
lv_obj_t *s_pause_layer = nullptr;   /* story paused: Nói | Đổi halves + "Chạm để nghe" pill */
lv_obj_t *s_resume_pill = nullptr;
lv_obj_t *s_play_hint = nullptr;     /* gesture cheat-sheet for the first few stories */
lv_obj_t *s_flash = nullptr;         /* big centre feedback bubble (pause/play/next/volume/talk) */
lv_obj_t *s_flash_ico = nullptr;
lv_obj_t *s_flash_lbl = nullptr;
int64_t s_flash_until_us = 0;
int64_t s_hint_until_us = 0;
int s_hint_shown = 0;
int64_t s_last_tap_us = 0;
int64_t s_switch_opened_us = 0;
bool s_touch_moved = false;
bool s_long_fired = false;

/* Story-Switch Confirm: two big lower halves (left = Đổi, right = Nghe tiếp) */
lv_obj_t *s_switch_modal = nullptr;
lv_obj_t *s_switch_wallet_lbl = nullptr;

/* OTA View widgets */
lv_obj_t *s_ota_pct_lbl = nullptr;
lv_obj_t *s_ota_ver_lbl = nullptr;

/* Normal Parent Screen widgets (reached via swipe left) */
lv_obj_t *s_parent_hdr = nullptr;
lv_obj_t *s_parent_hold_hint = nullptr;
lv_obj_t *s_ptab_missions = nullptr;
lv_obj_t *s_ptab_wallet = nullptr;
lv_obj_t *s_ptab_system = nullptr;
lv_obj_t *s_pbtn_tab[3] = {};
int s_parent_active_tab = 0;
app_mode_t s_parent_return_mode = APP_MODE_IDLE;

lv_obj_t *s_p_approve_box = nullptr;
lv_obj_t *s_p_approve_lbl = nullptr;
lv_obj_t *s_p_approve_good_lbl = nullptr;
lv_obj_t *s_p_active_box = nullptr;
lv_obj_t *s_p_active_lbl = nullptr;
lv_obj_t *s_p_launch_box = nullptr;
lv_obj_t *s_p_launch_btns[MAX_MISSION_TASKS] = {};
lv_obj_t *s_p_launch_lbls[MAX_MISSION_TASKS] = {};
char s_p_launch_ids[MAX_MISSION_TASKS][24] = {};
lv_obj_t *s_p_wallet_info = nullptr;
lv_obj_t *s_parent_info = nullptr;

/* Gesture & Touch-Follow Gaze state */
bool s_touch_down = false;
bool s_swipe_handled = false;
int32_t s_touch_start_x = 0;
int32_t s_touch_start_y = 0;
int64_t s_swipe_suppress_until_us = 0;
int64_t s_touch_gaze_until_us = 0;
float s_touch_gaze_x = 0.0f;
float s_touch_gaze_y = 0.0f;
int s_applied_rotation = -1;

/* Sensitive Parent action press-and-hold (default 1.5s, configurable) */
enum HoldAction {
    HOLD_NONE = 0,
    HOLD_APPROVE_GOOD,
    HOLD_APPROVE_BAD,
    HOLD_WALLET_PLUS,
    HOLD_WALLET_MINUS,
};
HoldAction s_hold_action = HOLD_NONE;
int64_t s_hold_start_us = 0;
bool s_hold_fired = false;

/* 25 FPS Procedural Face Animation State */
uint32_t s_rng = 0x5EED1234U;
int64_t s_next_blink_us = 0;
int64_t s_blink_start_us = 0;
bool s_double_blink_queued = false;
int64_t s_next_glance_us = 0;
int64_t s_glance_end_us = 0;
float s_glance_target_x = 0.0f;
float s_glance_target_y = 0.0f;
float s_gaze_cur_x = 0.0f;
float s_gaze_cur_y = 0.0f;
int64_t s_next_nose_twitch_us = 0;
int64_t s_nose_twitch_start_us = 0;
int64_t s_mode_entered_us = 0;

/* Cached visual state to avoid redundant LVGL invalidations */
app_mode_t s_last_mode = (app_mode_t)-1;
face_eye_t s_last_eye_l = (face_eye_t)-1;
face_eye_t s_last_eye_r = (face_eye_t)-1;
face_mouth_t s_last_mouth = (face_mouth_t)-1;
int s_last_eye_gx = 999;
int s_last_eye_gy = 999;
int s_last_nose_y = 999;
int s_last_mouth_y = 999;
int s_last_blush_opa = -1;
uint32_t s_last_bg_hex = 0x000000;
int s_last_brightness = -1;
int s_last_wallet_c = -1;
int s_last_wallet_s = -1;
int s_last_wallet_spc = -1;
int s_anim_tick = 0;

uint32_t fast_rand(void)
{
    s_rng = s_rng * 1664525U + 1013904223U;
    return s_rng;
}

int rand_range(int lo, int hi)
{
    if (hi <= lo) return lo;
    return lo + (int)(fast_rand() % (uint32_t)(hi - lo + 1));
}

bool is_swipe_suppressed(void)
{
    return esp_timer_get_time() < s_swipe_suppress_until_us;
}

bool expand_rect_bitmap(const uint8_t *src, int src_w, int src_h, int scale, lv_image_dsc_t *dst)
{
    int w = src_w * scale;
    int h = src_h * scale;
    size_t n = (size_t)w * (size_t)h;
    size_t bytes = n * 3;
    auto *buf = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return false;

    auto *rgb = (uint16_t *)buf;
    uint8_t *alpha = buf + n * 2;
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src + (y / scale) * src_w;
        for (int x = 0; x < w; x++) {
            uint8_t idx = row[x / scale];
            if (idx >= FACE_PALETTE_SIZE) idx = 0;
            rgb[y * w + x] = kFacePal565[idx];
            alpha[y * w + x] = kFaceAlpha[idx];
        }
    }

    memset(dst, 0, sizeof(*dst));
    dst->header.magic = LV_IMAGE_HEADER_MAGIC;
    dst->header.cf = LV_COLOR_FORMAT_RGB565A8;
    dst->header.w = (uint32_t)w;
    dst->header.h = (uint32_t)h;
    dst->header.stride = (uint32_t)(w * 2);
    dst->data_size = (uint32_t)bytes;
    dst->data = buf;
    return true;
}

void init_face_assets(void)
{
    if (s_assets_ready) return;
    size_t total = 0;
    for (int i = 0; i < FACE_EYE_COUNT; i++) {
        if (!expand_rect_bitmap(kFaceEyes[i], FACE_EYE_W, FACE_EYE_H, 4, &s_eyes_dsc[i])) return;
        total += s_eyes_dsc[i].data_size;
    }
    for (int i = 0; i < FACE_MOUTH_COUNT; i++) {
        if (!expand_rect_bitmap(kFaceMouths[i], FACE_MOUTH_W, FACE_MOUTH_H, 4, &s_mouths_dsc[i])) return;
        total += s_mouths_dsc[i].data_size;
    }
    if (!expand_rect_bitmap(kFacePart_NOSE, FACE_PART_NOSE_W, FACE_PART_NOSE_H, 4, &s_nose_dsc)) return;
    if (!expand_rect_bitmap(kFacePart_BLUSH, FACE_PART_BLUSH_W, FACE_PART_BLUSH_H, 4, &s_blush_dsc)) return;
    if (!expand_rect_bitmap(kFacePart_WHISKER, FACE_PART_WHISKER_W, FACE_PART_WHISKER_H, 3, &s_whisker_dsc)) return;
    if (!expand_rect_bitmap(kFacePart_CARROT, FACE_PART_CARROT_W, FACE_PART_CARROT_H, 2, &s_carrot_sm_dsc)) return;
    if (!expand_rect_bitmap(kFacePart_CARROT, FACE_PART_CARROT_W, FACE_PART_CARROT_H, 3, &s_carrot_lg_dsc)) return;
    if (!expand_rect_bitmap(kFacePart_STAR, FACE_PART_STAR_W, FACE_PART_STAR_H, 2, &s_star_sm_dsc)) return;
    if (!expand_rect_bitmap(kFacePart_BRUSH, FACE_PART_BRUSH_W, FACE_PART_BRUSH_H, 3, &s_brush_dsc)) return;
    if (!expand_rect_bitmap(kFacePart_ZZZ, FACE_PART_ZZZ_W, FACE_PART_ZZZ_H, 3, &s_zzz_dsc)) return;
    if (!expand_rect_bitmap(kFacePart_SPARKLE, FACE_PART_SPARKLE_W, FACE_PART_SPARKLE_H, 3, &s_sparkle_lg_dsc)) return;
    if (!expand_rect_bitmap(kFacePart_SPARKLE, FACE_PART_SPARKLE_W, FACE_PART_SPARKLE_H, 2, &s_sparkle_sm_dsc)) return;

    total += s_nose_dsc.data_size + s_blush_dsc.data_size + s_whisker_dsc.data_size +
             s_carrot_sm_dsc.data_size + s_carrot_lg_dsc.data_size + s_star_sm_dsc.data_size +
             s_brush_dsc.data_size + s_zzz_dsc.data_size + s_sparkle_lg_dsc.data_size +
             s_sparkle_sm_dsc.data_size;
    s_assets_ready = true;
    ESP_LOGI(TAG, "Bunny Face pixel assets ready in PSRAM (%u KB, safe_r=%d px, free PSRAM=%u KB)",
             (unsigned)(total / 1024), kSafeR,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}

void apply_brightness(int pct)
{
    if (pct == s_last_brightness) return;
    s_last_brightness = pct;
    bsp_display_brightness_set(pct);
}

void apply_screen_bg(uint32_t hex)
{
    if (hex == s_last_bg_hex) return;
    s_last_bg_hex = hex;
    lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(hex), 0);
}

void wake_brightness(void)
{
    app_state_touch_activity();
    apply_brightness(kBrightNormal);
}

lv_obj_t *make_fullscreen_layer(lv_obj_t *parent)
{
    lv_obj_t *cont = lv_obj_create(parent);
    lv_obj_remove_style_all(cont);
    lv_obj_set_size(cont, kScreen, kScreen);
    lv_obj_center(cont);
    lv_obj_clear_flag(cont, LV_OBJ_FLAG_SCROLLABLE);
    return cont;
}

void style_pressable(lv_obj_t *btn, lv_color_t bg);

lv_obj_t *create_pill_btn(lv_obj_t *parent, int w, int h, lv_color_t bg, const char *text,
                          lv_color_t fg, lv_obj_t **lbl_out = nullptr, const lv_font_t *font = nullptr)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, h / 2, 0);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 4, 0);
    style_pressable(btn, bg);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font ? font : &f16, 0);
    lv_obj_set_style_text_color(lbl, fg, 0);
    lv_obj_center(lbl);
    if (lbl_out) *lbl_out = lbl;
    return btn;
}

/* Short UI tick on press. Skipped while the speaker is owned by a story (playing or paused),
 * the mic is open, or OTA runs - audio_hw never waits behind those sessions. */
void play_tick_sound(void)
{
    app_mode_t m = app_state_get_mode();
    if (m == APP_MODE_LISTENING || m == APP_MODE_THINKING || m == APP_MODE_OTA) return;
    if (audio_player_is_active()) return;
    int vol = app_state_get_volume();
    audio_hw_play_tick_async(vol > 70 ? 70 : vol);
}

void on_any_btn_pressed(lv_event_t *)
{
    wake_brightness();
    play_tick_sound();
}

/* Pressed-state feedback: darker colour + 4 px "push" + tick sound. */
void style_pressable(lv_obj_t *btn, lv_color_t bg)
{
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_bg_color(btn, lv_color_darken(bg, LV_OPA_30), LV_STATE_PRESSED);
    lv_obj_set_style_translate_y(btn, 4, LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn, on_any_btn_pressed, LV_EVENT_PRESSED, nullptr);
}

/* Fullscreen, transparent, NON-clickable container: taps that miss its children fall
 * through to whatever is underneath (e.g. the face). */
lv_obj_t *make_passthrough_layer(lv_obj_t *parent)
{
    lv_obj_t *c = make_fullscreen_layer(parent);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_CLICKABLE);
    return c;
}

/* Big action segment given in centre-relative coords [x0,x1) x [y0,y1). Must live in a
 * fullscreen parent whose origin is the screen's top-left. */
lv_obj_t *create_segment_btn(lv_obj_t *parent, int x0, int y0, int x1, int y1, lv_color_t bg, int radius)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_pos(btn, kCenter + x0, kCenter + y0);
    lv_obj_set_size(btn, x1 - x0, y1 - y0);
    lv_obj_set_style_radius(btn, radius, 0);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 0, 0);
    style_pressable(btn, bg);
    return btn;
}

/* Place a child label so its centre lands on screen point (px, py) (centre-relative). */
lv_obj_t *seg_label(lv_obj_t *seg, int x0, int y0, int x1, int y1, int px, int py,
                    const char *text, const lv_font_t *font, lv_color_t fg)
{
    lv_obj_t *lbl = lv_label_create(seg);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, fg, 0);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, px - (x0 + x1) / 2, py - (y0 + y1) / 2);
    return lbl;
}

/* Half-width of the visible (safe) circle at height y. */
int safe_half_width(int y)
{
    int r2 = kSafeR * kSafeR - y * y;
    return r2 > 0 ? (int)sqrtf((float)r2) : 0;
}

void show_flash(const char *sym, const char *text)
{
    if (!s_flash) return;
    lv_label_set_text(s_flash_ico, sym);
    lv_label_set_text(s_flash_lbl, text ? text : "");
    lv_obj_clear_flag(s_flash, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_flash);
    s_flash_until_us = esp_timer_get_time() + kFlashUs;
}

bool accept_tap(void)
{
    if (is_swipe_suppressed()) return false;
    int64_t now = esp_timer_get_time();
    if (now - s_last_tap_us < kTapDebounceUs) return false;
    s_last_tap_us = now;
    return true;
}

bool snap_play_paused(void)
{
    static app_state_snapshot_t s;
    app_state_get(&s);
    return s.play_paused;
}

bool switch_confirm_is_open(void)
{
    story_turn_state_t st;
    app_state_get_story_turn(&st);
    return st.switch_confirm_open;
}

void load_hint_count(void)
{
    nvs_handle_t h = 0;
    if (nvs_open("ui", NVS_READONLY, &h) != ESP_OK) return;
    int32_t v = 0;
    if (nvs_get_i32(h, "hint_n", &v) == ESP_OK) s_hint_shown = (int)v;
    nvs_close(h);
}

void save_hint_count(void)
{
    nvs_handle_t h = 0;
    if (nvs_open("ui", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "hint_n", s_hint_shown);
    nvs_commit(h);
    nvs_close(h);
}

lv_obj_t *build_page_dots(lv_obj_t *parent, int active_idx, bool light_bg)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, 32, 8);
    lv_obj_align(bar, LV_ALIGN_CENTER, 0, kSafeR - 16);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);

    lv_color_t active_c = light_bg ? C_ORANGE : C_PEACH;
    lv_color_t dim_c = light_bg ? lv_color_hex(0xB89F8D) : C_MUTED;
    for (int i = 0; i < 2; i++) {
        lv_obj_t *dot = lv_obj_create(bar);
        lv_obj_remove_style_all(dot);
        bool active = (i == active_idx);
        lv_obj_set_size(dot, active ? 14 : 6, 6);
        lv_obj_set_style_radius(dot, 3, 0);
        lv_obj_set_style_bg_color(dot, active ? active_c : dim_c, 0);
        lv_obj_set_style_bg_opa(dot, active ? LV_OPA_COVER : LV_OPA_60, 0);
        lv_obj_align(dot, i == 0 ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    }
    return bar;
}

void cancel_parent_hold(void)
{
    s_hold_action = HOLD_NONE;
    s_hold_fired = false;
    if (s_ring_arc) {
        lv_obj_set_style_arc_width(s_ring_arc, 8, LV_PART_INDICATOR);
    }
}

void execute_hold_action(HoldAction act)
{
    switch (act) {
    case HOLD_APPROVE_GOOD: mission_mgr_approve_pending("good"); break;
    case HOLD_APPROVE_BAD:  mission_mgr_approve_pending("bad"); break;
    case HOLD_WALLET_PLUS:
        mission_mgr_adjust_wallet(1);
        mission_mgr_play_chime(MISSION_CHIME_BELL);
        break;
    case HOLD_WALLET_MINUS:
        mission_mgr_adjust_wallet(-1);
        mission_mgr_play_chime(MISSION_CHIME_BELL);
        break;
    default: break;
    }
}

void select_parent_tab(int tab)
{
    cancel_parent_hold();
    s_parent_active_tab = tab;
    lv_obj_t *tabs[3] = {s_ptab_missions, s_ptab_wallet, s_ptab_system};
    for (int i = 0; i < 3; i++) {
        if (i == tab) {
            lv_obj_clear_flag(tabs[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(s_pbtn_tab[i], C_PEACH, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(s_pbtn_tab[i], 0), C_BG_DARK, 0);
        } else {
            lv_obj_add_flag(tabs[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_color(s_pbtn_tab[i], C_CARD_SOFT, 0);
            lv_obj_set_style_text_color(lv_obj_get_child(s_pbtn_tab[i], 0), C_CREAM, 0);
        }
    }
    static const char *kHeaders[3] = {"Phụ Huynh • Nhiệm Vụ", "Phụ Huynh • Ví Cà Rốt", "Phụ Huynh • Hệ Thống"};
    lv_label_set_text(s_parent_hdr, kHeaders[tab]);
}

void open_parent_screen(app_mode_t from_mode)
{
    if (from_mode == APP_MODE_TASK_ACTIVE || from_mode == APP_MODE_TASK_PENDING ||
        from_mode == APP_MODE_NO_CARROTS) {
        s_parent_return_mode = from_mode;
    } else {
        s_parent_return_mode = APP_MODE_IDLE;
    }
    select_parent_tab(0);
    app_state_set_mode(APP_MODE_PARENT_HOME);
}

void close_parent_screen(void)
{
    cancel_parent_hold();
    app_mode_t target = s_parent_return_mode;
    if (target == APP_MODE_PARENT_HOME) target = APP_MODE_IDLE;
    app_state_set_mode(target);
}

/* ---- Face & Control Event Callbacks ---- */

void on_face_pressed(lv_event_t *)
{
    s_long_fired = false;
    s_touch_moved = false;
}

/* Whole-face short tap. IDLE: talk. PLAYING: pause/resume. LISTENING: stop early (the
 * voice task still cancels locally when no voice energy was captured). */
void on_face_tapped(lv_event_t *)
{
    if (is_swipe_suppressed() || s_long_fired) return;
    int64_t now = esp_timer_get_time();
    bool was_dim = (s_last_brightness == kBrightDimPlay);
    app_mode_t m = app_state_get_mode();
    switch (m) {
    case APP_MODE_LISTENING:
        wake_brightness();
        if (now - s_mode_entered_us < kListenTapGuardUs) return;
        if (!accept_tap()) return;
        voice_vad_trigger();
        break;
    case APP_MODE_IDLE:
    case APP_MODE_REJECT:
        wake_brightness();
        if (!accept_tap()) return;
        voice_vad_trigger();
        break;
    case APP_MODE_SLEEP:
    case APP_MODE_TASK_RESULT:
    case APP_MODE_NO_CARROTS:
    case APP_MODE_TASK_PENDING:
        wake_brightness();
        if (!accept_tap()) return;
        app_state_set_mode(APP_MODE_IDLE);
        break;
    case APP_MODE_PLAYING: {
        wake_brightness();
        if (switch_confirm_is_open()) return; /* only the two big halves act */
        if (!accept_tap()) return;
        if (was_dim) return;                  /* first tap on a dimmed screen only wakes it */
        audio_player_toggle_pause();
        bool paused = snap_play_paused();
        show_flash(paused ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY, paused ? "Dừng" : "Nghe tiếp");
        break;
    }
    default:
        wake_brightness();
        break;
    }
}

/* Long press anywhere on the face = talk to Thỏ (works while a story plays). */
void on_face_long_pressed(lv_event_t *)
{
    if (is_swipe_suppressed() || s_touch_moved) return;
    app_mode_t m = app_state_get_mode();
    if (m == APP_MODE_PLAYING) {
        if (switch_confirm_is_open()) return;
    } else if (m != APP_MODE_IDLE && m != APP_MODE_REJECT && m != APP_MODE_SLEEP) {
        return;
    }
    s_long_fired = true;
    s_swipe_handled = true;
    s_last_tap_us = esp_timer_get_time();
    wake_brightness();
    show_flash(LV_SYMBOL_AUDIO, "Bé nói đi!");
    voice_vad_trigger();
}

void request_story_switch(bool prev)
{
    bool has_prev = prev && voice_vad_has_prev_story();
    show_flash(prev ? LV_SYMBOL_PREV : LV_SYMBOL_NEXT, has_prev ? "Truyện trước" : "Truyện khác");
    if (prev) mission_mgr_request_prev_story();
    else mission_mgr_request_next_story();
}

void adjust_volume_with_flash(int delta)
{
    audio_player_adjust_volume(delta);
    int v = app_state_get_volume();
    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", v);
    show_flash(v >= 50 ? LV_SYMBOL_VOLUME_MAX : (v > 0 ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_MUTE), buf);
}

void on_paused_talk(lv_event_t *)
{
    if (!accept_tap()) return;
    wake_brightness();
    voice_vad_trigger();
}

void on_paused_next(lv_event_t *)
{
    if (!accept_tap()) return;
    wake_brightness();
    request_story_switch(false);
}

void on_task_done_clicked(lv_event_t *)
{
    if (esp_timer_get_time() - s_mode_entered_us < kTaskDoneArmUs) return;
    if (!accept_tap()) return;
    wake_brightness();
    mission_mgr_finish_active_task();
}

void on_home_clicked(lv_event_t *)
{
    if (!accept_tap()) return;
    wake_brightness();
    app_state_set_mode(APP_MODE_IDLE);
}

void on_switch_yes(lv_event_t *)
{
    if (esp_timer_get_time() - s_switch_opened_us < kModalArmUs) return;
    if (!accept_tap()) return;
    wake_brightness();
    mission_mgr_confirm_switch_yes();
}

void on_switch_no(lv_event_t *)
{
    if (esp_timer_get_time() - s_switch_opened_us < kModalArmUs) return;
    if (!accept_tap()) return;
    wake_brightness();
    mission_mgr_confirm_switch_no();
}

void on_parent_tab_click(lv_event_t *e)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    select_parent_tab((int)(intptr_t)lv_event_get_user_data(e));
}

void on_parent_check_ota(lv_event_t *)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    close_parent_screen();
    app_state_set_notice("Đang kiểm tra bản cập nhật...", 2500);
    ota_updater_check_now();
}

void on_sensitive_parent_btn(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    HoldAction act = (HoldAction)(intptr_t)lv_event_get_user_data(e);
    device_config_t cfg;
    app_state_get_config(&cfg);
    int hold_ms = cfg.parent_confirm_hold_ms;

    if (code == LV_EVENT_PRESSED) {
        wake_brightness();
        if (hold_ms <= 0) return;
        s_hold_action = act;
        s_hold_start_us = esp_timer_get_time();
        s_hold_fired = false;
    } else if (code == LV_EVENT_CLICKED) {
        if (is_swipe_suppressed()) return;
        if (hold_ms <= 0) {
            wake_brightness();
            execute_hold_action(act);
        }
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_hold_action == act) {
            int64_t held_ms = (esp_timer_get_time() - s_hold_start_us) / 1000LL;
            bool fired = s_hold_fired;
            cancel_parent_hold();
            if (!fired && !is_swipe_suppressed() && hold_ms > 0 && held_ms >= 30 && held_ms < hold_ms) {
                char msg[64];
                snprintf(msg, sizeof(msg), "Giữ %.1fs để xác nhận!", (float)hold_ms / 1000.0f);
                app_state_set_notice(msg, 1800);
            }
        }
    }
}

void on_parent_approve_cancel(lv_event_t *)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    mission_mgr_approve_pending("cancel");
    app_state_set_mode(APP_MODE_IDLE);
}

void on_parent_finish_active(lv_event_t *)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    mission_mgr_finish_active_task();
}

void on_parent_cancel_active(lv_event_t *)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    mission_mgr_cancel_active_task();
}

void on_parent_start_task(lv_event_t *e)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx >= 0 && idx < MAX_MISSION_TASKS && s_p_launch_ids[idx][0]) {
        mission_mgr_start_task(s_p_launch_ids[idx]);
    }
}

/* ---- Builders ---- */

void build_face_layer(lv_obj_t *scr)
{
    s_face_layer = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_face_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_face_layer, on_face_pressed, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(s_face_layer, on_face_tapped, LV_EVENT_SHORT_CLICKED, nullptr);
    lv_obj_add_event_cb(s_face_layer, on_face_long_pressed, LV_EVENT_LONG_PRESSED, nullptr);

    auto make_part_img = [&](const lv_image_dsc_t *dsc, int dx, int dy) {
        lv_obj_t *im = lv_image_create(s_face_layer);
        if (s_assets_ready && dsc && dsc->data) lv_image_set_src(im, dsc);
        lv_obj_align(im, LV_ALIGN_CENTER, dx, dy);
        lv_obj_clear_flag(im, LV_OBJ_FLAG_CLICKABLE);
        return im;
    };

    /* Cheeks & Whiskers */
    s_blush_l = make_part_img(&s_blush_dsc, -78, 18);
    s_blush_r = make_part_img(&s_blush_dsc, 78, 18);
    s_whisk_l = make_part_img(&s_whisker_dsc, -108, 16);
    s_whisk_r = make_part_img(&s_whisker_dsc, 108, 16);
    lv_obj_set_style_image_opa(s_whisk_l, LV_OPA_70, 0);
    lv_obj_set_style_image_opa(s_whisk_r, LV_OPA_70, 0);

    /* Eyes, Nose, Mouth */
    s_eye_l = make_part_img(&s_eyes_dsc[FACE_EYE_OPEN], -56, -26);
    s_eye_r = make_part_img(&s_eyes_dsc[FACE_EYE_OPEN], 56, -26);
    s_nose = make_part_img(&s_nose_dsc, 0, 4);
    s_mouth = make_part_img(&s_mouths_dsc[FACE_MOUTH_SMILE], 0, 34);

    /* Props (hidden by default) */
    s_prop_zzz = make_part_img(&s_zzz_dsc, 76, -78);
    lv_obj_add_flag(s_prop_zzz, LV_OBJ_FLAG_HIDDEN);

    for (int i = 0; i < 3; i++) {
        lv_obj_t *d = lv_obj_create(s_face_layer);
        lv_obj_remove_style_all(d);
        lv_obj_set_size(d, 10, 10);
        lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(d, i == 2 ? C_PEACH : C_LAVENDER, 0);
        lv_obj_set_style_bg_opa(d, LV_OPA_COVER, 0);
        lv_obj_align(d, LV_ALIGN_CENTER, 56 + i * 16, -82);
        lv_obj_clear_flag(d, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(d, LV_OBJ_FLAG_HIDDEN);
        s_prop_dots[i] = d;
    }

    s_prop_eat_carrot = make_part_img(&s_carrot_lg_dsc, 44, 62);
    lv_obj_add_flag(s_prop_eat_carrot, LV_OBJ_FLAG_HIDDEN);

    s_prop_brush = make_part_img(&s_brush_dsc, 18, 44);
    lv_obj_add_flag(s_prop_brush, LV_OBJ_FLAG_HIDDEN);

    static const int kSparkPos[5][2] = {{-94, -72}, {94, -70}, {-102, 58}, {100, 56}, {0, -104}};
    for (int i = 0; i < 5; i++) {
        s_prop_sparkles[i] = make_part_img(i % 2 == 0 ? &s_sparkle_lg_dsc : &s_sparkle_sm_dsc,
                                           kSparkPos[i][0], kSparkPos[i][1]);
        lv_obj_add_flag(s_prop_sparkles[i], LV_OBJ_FLAG_HIDDEN);
    }

    /* Minimal Chin Wallet Pill (carrot + star) */
    s_chin_wallet = lv_obj_create(s_face_layer);
    lv_obj_set_size(s_chin_wallet, 132, 28);
    lv_obj_align(s_chin_wallet, LV_ALIGN_CENTER, 0, 102);
    lv_obj_set_style_radius(s_chin_wallet, 14, 0);
    lv_obj_set_style_bg_color(s_chin_wallet, C_FUR_PILL, 0);
    lv_obj_set_style_bg_opa(s_chin_wallet, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_chin_wallet, 1, 0);
    lv_obj_set_style_border_color(s_chin_wallet, C_FUR_BORDER, 0);
    lv_obj_set_style_pad_all(s_chin_wallet, 0, 0);
    lv_obj_clear_flag(s_chin_wallet, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_chin_wallet, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *ic_c = lv_image_create(s_chin_wallet);
    if (s_assets_ready) lv_image_set_src(ic_c, &s_carrot_sm_dsc);
    lv_obj_align(ic_c, LV_ALIGN_LEFT_MID, 8, 0);

    s_wallet_carrots_lbl = lv_label_create(s_chin_wallet);
    lv_label_set_text(s_wallet_carrots_lbl, "5");
    lv_obj_set_style_text_font(s_wallet_carrots_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_wallet_carrots_lbl, C_INK, 0);
    lv_obj_align(s_wallet_carrots_lbl, LV_ALIGN_LEFT_MID, 34, 0);

    lv_obj_t *ic_s = lv_image_create(s_chin_wallet);
    if (s_assets_ready) lv_image_set_src(ic_s, &s_star_sm_dsc);
    lv_obj_align(ic_s, LV_ALIGN_LEFT_MID, 66, 0);

    s_wallet_stars_lbl = lv_label_create(s_chin_wallet);
    lv_label_set_text(s_wallet_stars_lbl, "0/5");
    lv_obj_set_style_text_font(s_wallet_stars_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_wallet_stars_lbl, C_GOLD_INK, 0);
    lv_obj_align(s_wallet_stars_lbl, LV_ALIGN_LEFT_MID, 92, 0);

    /* Mission countdown digits (top, above the eyes) */
    s_chin_timer = lv_label_create(s_face_layer);
    lv_label_set_text(s_chin_timer, "00:00");
    lv_obj_set_style_text_font(s_chin_timer, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_chin_timer, C_INK, 0);
    lv_obj_align(s_chin_timer, LV_ALIGN_CENTER, 0, -(kSafeR - 40));
    lv_obj_add_flag(s_chin_timer, LV_OBJ_FLAG_HIDDEN);

    /* Short Chin Caption (kept compact inside safe radius) */
    s_chin_caption = lv_label_create(s_face_layer);
    lv_label_set_text(s_chin_caption, "");
    lv_obj_set_width(s_chin_caption, 210);
    lv_label_set_long_mode(s_chin_caption, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_chin_caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_chin_caption, &f16, 0);
    lv_obj_set_style_text_color(s_chin_caption, C_INK_SOFT, 0);
    lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 108);
    lv_obj_add_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);

    /* One short, big line above the eyes */
    s_top_caption = lv_label_create(s_face_layer);
    lv_label_set_text(s_top_caption, "");
    lv_obj_set_width(s_top_caption, 2 * safe_half_width(kSafeR - 30) - 8);
    lv_label_set_long_mode(s_top_caption, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_top_caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_top_caption, &f20, 0);
    lv_obj_set_style_text_color(s_top_caption, C_INK, 0);
    lv_obj_align(s_top_caption, LV_ALIGN_CENTER, 0, -(kSafeR - 42));
    lv_obj_add_flag(s_top_caption, LV_OBJ_FLAG_HIDDEN);

    /* Full-width bottom segments: "Xong rồi!" (task) and "Về màn chính" (no carrots).
     * Visible part ~260 x 100 px inside the shell; the touch area runs to the screen edge. */
    const int seg_cy = (kBottomSegTop + kSafeR) / 2 - 4;
    s_chin_done_btn = create_segment_btn(s_face_layer, -kCenter, kBottomSegTop, kCenter, kCenter, C_MINT, 36);
    seg_label(s_chin_done_btn, -kCenter, kBottomSegTop, kCenter, kCenter, 0, seg_cy - 14,
              LV_SYMBOL_OK, &lv_font_montserrat_28, C_BG_DARK);
    seg_label(s_chin_done_btn, -kCenter, kBottomSegTop, kCenter, kCenter, 0, seg_cy + 16,
              "Xong rồi!", &f20, C_BG_DARK);
    lv_obj_add_event_cb(s_chin_done_btn, on_task_done_clicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(s_chin_done_btn, LV_OBJ_FLAG_HIDDEN);

    s_home_seg = create_segment_btn(s_face_layer, -kCenter, kBottomSegTop, kCenter, kCenter, C_PEACH, 36);
    seg_label(s_home_seg, -kCenter, kBottomSegTop, kCenter, kCenter, 0, seg_cy - 14,
              LV_SYMBOL_HOME, &lv_font_montserrat_28, C_BG_DARK);
    seg_label(s_home_seg, -kCenter, kBottomSegTop, kCenter, kCenter, 0, seg_cy + 16,
              "Về màn chính", &f20, C_BG_DARK);
    lv_obj_add_event_cb(s_home_seg, on_home_clicked, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_flag(s_home_seg, LV_OBJ_FLAG_HIDDEN);

    /* Story paused: tap the face (top) = continue; two big halves below = Nói | Đổi */
    s_pause_layer = make_passthrough_layer(s_face_layer);
    lv_obj_add_flag(s_pause_layer, LV_OBJ_FLAG_HIDDEN);
    {
        const int half = kSegGap / 2;
        const int lcy = (kSplitTop + kSafeR) / 2 - 6;
        const int lcx = (safe_half_width(lcy) + half) / 2 + 4;
        lv_obj_t *b_talk = create_segment_btn(s_pause_layer, -kCenter, kSplitTop, -half, kCenter, C_PEACH, 40);
        seg_label(b_talk, -kCenter, kSplitTop, -half, kCenter, -lcx, lcy - 16, LV_SYMBOL_AUDIO, &lv_font_montserrat_28, C_BG_DARK);
        seg_label(b_talk, -kCenter, kSplitTop, -half, kCenter, -lcx, lcy + 16, "Nói", &f20, C_BG_DARK);
        lv_obj_add_event_cb(b_talk, on_paused_talk, LV_EVENT_CLICKED, nullptr);

        lv_obj_t *b_next = create_segment_btn(s_pause_layer, half, kSplitTop, kCenter, kCenter, C_SKY, 40);
        seg_label(b_next, half, kSplitTop, kCenter, kCenter, lcx, lcy - 16, LV_SYMBOL_NEXT, &lv_font_montserrat_28, C_BG_DARK);
        seg_label(b_next, half, kSplitTop, kCenter, kCenter, lcx, lcy + 16, "Đổi", &f20, C_BG_DARK);
        lv_obj_add_event_cb(b_next, on_paused_next, LV_EVENT_CLICKED, nullptr);

        s_resume_pill = lv_obj_create(s_pause_layer);
        lv_obj_remove_style_all(s_resume_pill);
        lv_obj_set_size(s_resume_pill, 168, 38);
        lv_obj_set_style_radius(s_resume_pill, 19, 0);
        lv_obj_set_style_bg_color(s_resume_pill, C_INK, 0);
        lv_obj_set_style_bg_opa(s_resume_pill, LV_OPA_80, 0);
        lv_obj_align(s_resume_pill, LV_ALIGN_CENTER, 0, -(kSafeR - 44));
        lv_obj_clear_flag(s_resume_pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *rl = lv_label_create(s_resume_pill);
        lv_label_set_text(rl, LV_SYMBOL_PLAY "  Chạm để nghe");
        lv_obj_set_style_text_font(rl, &f16, 0);
        lv_obj_set_style_text_color(rl, C_CREAM, 0);
        lv_obj_center(rl);
    }

    /* Gesture cheat-sheet for the first few stories (2 x 2, icon + 1-2 words) */
    s_play_hint = lv_obj_create(s_face_layer);
    lv_obj_remove_style_all(s_play_hint);
    lv_obj_set_size(s_play_hint, 236, 72);
    lv_obj_set_style_radius(s_play_hint, 26, 0);
    lv_obj_set_style_bg_color(s_play_hint, C_FUR_PILL, 0);
    lv_obj_set_style_bg_opa(s_play_hint, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_play_hint, 2, 0);
    lv_obj_set_style_border_color(s_play_hint, C_FUR_BORDER, 0);
    lv_obj_align(s_play_hint, LV_ALIGN_CENTER, 0, 58);
    lv_obj_clear_flag(s_play_hint, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_play_hint, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_play_hint, LV_OBJ_FLAG_HIDDEN);
    {
        static const char *kHint[4] = {
            LV_SYMBOL_PAUSE " Chạm: Dừng",
            LV_SYMBOL_AUDIO " Giữ: Nói",
            LV_SYMBOL_LEFT LV_SYMBOL_RIGHT " Đổi truyện",
            LV_SYMBOL_UP LV_SYMBOL_DOWN " To / nhỏ",
        };
        static const int kHx[4] = {-58, 58, -58, 58};
        static const int kHy[4] = {-17, -17, 17, 17};
        for (int i = 0; i < 4; i++) {
            lv_obj_t *l = lv_label_create(s_play_hint);
            lv_label_set_text(l, kHint[i]);
            lv_obj_set_style_text_font(l, &f16, 0);
            lv_obj_set_style_text_color(l, C_INK, 0);
            lv_obj_align(l, LV_ALIGN_CENTER, kHx[i], kHy[i]);
        }
    }

    /* Discoverable 2-page indicator dots */
    s_face_dots = build_page_dots(s_face_layer, 0, true);

    /* Big centre feedback bubble (top-most in the face layer) */
    s_flash = lv_obj_create(s_face_layer);
    lv_obj_remove_style_all(s_flash);
    lv_obj_set_size(s_flash, 116, 116);
    lv_obj_set_style_radius(s_flash, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_flash, C_INK, 0);
    lv_obj_set_style_bg_opa(s_flash, LV_OPA_80, 0);
    lv_obj_align(s_flash, LV_ALIGN_CENTER, 0, -6);
    lv_obj_clear_flag(s_flash, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_flash, LV_OBJ_FLAG_HIDDEN);
    s_flash_ico = lv_label_create(s_flash);
    lv_label_set_text(s_flash_ico, LV_SYMBOL_PAUSE);
    lv_obj_set_style_text_font(s_flash_ico, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_flash_ico, C_CREAM, 0);
    lv_obj_align(s_flash_ico, LV_ALIGN_CENTER, 0, -14);
    s_flash_lbl = lv_label_create(s_flash);
    lv_label_set_text(s_flash_lbl, "");
    lv_obj_set_style_text_font(s_flash_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_flash_lbl, C_CREAM, 0);
    lv_obj_align(s_flash_lbl, LV_ALIGN_CENTER, 0, 22);
}

void build_switch_confirm_modal(lv_obj_t *scr)
{
    /* Fullscreen tap-absorber: while open, ONLY the two big halves act (no accidental pause).
     * The bunny's eyes stay visible between the question and the halves. */
    s_switch_modal = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_switch_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *msg = lv_label_create(s_switch_modal);
    lv_label_set_text(msg, "Đổi truyện khác?");
    lv_obj_set_style_text_font(msg, &f20, 0);
    lv_obj_set_style_text_color(msg, C_INK, 0);
    lv_obj_align(msg, LV_ALIGN_CENTER, 0, -(kSafeR - 42));

    s_switch_wallet_lbl = lv_label_create(s_switch_modal);
    lv_label_set_text(s_switch_wallet_lbl, "Tốn 1 cà rốt • còn 5");
    lv_obj_set_style_text_font(s_switch_wallet_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_switch_wallet_lbl, C_ORANGE, 0);
    lv_obj_align(s_switch_wallet_lbl, LV_ALIGN_CENTER, 0, -(kSafeR - 66));

    const int half = kSegGap / 2;
    /* 3-line content (icon / word / cost) kept well inside the rim ring */
    const int lcy = (kSplitTop + kSafeR) / 2 - 12;
    const int lcx = (safe_half_width(lcy) + half) / 2 - 6;

    lv_obj_t *btn_yes = create_segment_btn(s_switch_modal, -kCenter, kSplitTop, -half, kCenter, C_PEACH, 40);
    seg_label(btn_yes, -kCenter, kSplitTop, -half, kCenter, -lcx, lcy - 30, LV_SYMBOL_NEXT, &lv_font_montserrat_28, C_BG_DARK);
    seg_label(btn_yes, -kCenter, kSplitTop, -half, kCenter, -lcx, lcy, "Đổi", &f20, C_BG_DARK);
    /* "-1 [carrot]" cost badge under the word */
    lv_obj_t *cost = lv_obj_create(btn_yes);
    lv_obj_remove_style_all(cost);
    lv_obj_set_size(cost, 56, 26);
    lv_obj_clear_flag(cost, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(cost, LV_ALIGN_CENTER, -lcx - (-kCenter - half) / 2, lcy + 24 - (kSplitTop + kCenter) / 2);
    lv_obj_t *cost_l = lv_label_create(cost);
    lv_label_set_text(cost_l, "-1");
    lv_obj_set_style_text_font(cost_l, &f20, 0);
    lv_obj_set_style_text_color(cost_l, C_BG_DARK, 0);
    lv_obj_align(cost_l, LV_ALIGN_LEFT_MID, 2, 0);
    lv_obj_t *cost_i = lv_image_create(cost);
    if (s_assets_ready) lv_image_set_src(cost_i, &s_carrot_sm_dsc);
    lv_obj_align(cost_i, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_add_event_cb(btn_yes, on_switch_yes, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_no = create_segment_btn(s_switch_modal, half, kSplitTop, kCenter, kCenter, C_MINT, 40);
    seg_label(btn_no, half, kSplitTop, kCenter, kCenter, lcx, lcy - 30, LV_SYMBOL_PLAY, &lv_font_montserrat_28, C_BG_DARK);
    seg_label(btn_no, half, kSplitTop, kCenter, kCenter, lcx, lcy + 12, "Nghe\ntiếp", &f20, C_BG_DARK);
    lv_obj_add_event_cb(btn_no, on_switch_no, LV_EVENT_CLICKED, nullptr);
}

void build_ota_view(lv_obj_t *scr)
{
    s_view_ota = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_ota, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *lbl = lv_label_create(s_view_ota);
    lv_label_set_text(lbl, "Cập nhật phần mềm");
    lv_obj_set_style_text_font(lbl, &f20, 0);
    lv_obj_set_style_text_color(lbl, C_CREAM, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, -48);

    s_ota_pct_lbl = lv_label_create(s_view_ota);
    lv_label_set_text(s_ota_pct_lbl, "0%");
    lv_obj_set_style_text_font(s_ota_pct_lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_ota_pct_lbl, C_SKY, 0);
    lv_obj_align(s_ota_pct_lbl, LV_ALIGN_CENTER, 0, 0);

    s_ota_ver_lbl = lv_label_create(s_view_ota);
    lv_label_set_text(s_ota_ver_lbl, "Đang tải...");
    lv_obj_set_style_text_font(s_ota_ver_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_ota_ver_lbl, C_MUTED, 0);
    lv_obj_align(s_ota_ver_lbl, LV_ALIGN_CENTER, 0, 44);
}

void build_parent_view(lv_obj_t *scr)
{
    /* Normal dark UI inside the safe circle (NOT a face). v0.6: every button >= 58 px tall,
     * main actions 122 x 64, tabs are a bottom band of 3 big segments. */
    s_view_parent = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_parent, LV_OBJ_FLAG_HIDDEN);

    s_parent_hdr = lv_label_create(s_view_parent);
    lv_label_set_text(s_parent_hdr, "Phụ Huynh • Nhiệm Vụ");
    lv_obj_set_style_text_font(s_parent_hdr, &f16, 0);
    lv_obj_set_style_text_color(s_parent_hdr, C_PEACH, 0);
    lv_obj_align(s_parent_hdr, LV_ALIGN_CENTER, 0, -(kSafeR - 42));

    s_parent_hold_hint = lv_label_create(s_view_parent);
    lv_label_set_text(s_parent_hold_hint, "Giữ 1.5s xác nhận • Quẹt phải về");
    lv_obj_set_width(s_parent_hold_hint, 2 * safe_half_width(kSafeR - 54) - 8);
    lv_label_set_long_mode(s_parent_hold_hint, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_parent_hold_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_parent_hold_hint, &f16, 0);
    lv_obj_set_style_text_color(s_parent_hold_hint, C_MUTED, 0);
    lv_obj_align(s_parent_hold_hint, LV_ALIGN_CENTER, 0, -(kSafeR - 64));

    /* Tab bodies are fullscreen pass-through layers so children align to the screen centre. */
    auto make_tab_body = [&](lv_obj_t *parent) { return make_passthrough_layer(parent); };
    const int bw = 122, bh = 64, bx = 63;

    /* Tab 0: Missions / Approval */
    s_ptab_missions = make_tab_body(s_view_parent);

    s_p_approve_box = make_passthrough_layer(s_ptab_missions);
    lv_obj_add_flag(s_p_approve_box, LV_OBJ_FLAG_HIDDEN);

    s_p_approve_lbl = lv_label_create(s_p_approve_box);
    lv_label_set_text(s_p_approve_lbl, "Chờ duyệt:");
    lv_obj_set_width(s_p_approve_lbl, 236);
    lv_label_set_long_mode(s_p_approve_lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_p_approve_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_p_approve_lbl, &f20, 0);
    lv_obj_set_style_text_color(s_p_approve_lbl, C_CREAM, 0);
    lv_obj_align(s_p_approve_lbl, LV_ALIGN_CENTER, 0, -62);

    lv_obj_t *btn_good = create_pill_btn(s_p_approve_box, bw, bh, C_MINT, "Tốt (+1)", C_BG_DARK, &s_p_approve_good_lbl, &f20);
    lv_obj_set_style_radius(btn_good, 22, 0);
    lv_obj_align(btn_good, LV_ALIGN_CENTER, -bx, -6);
    lv_obj_add_event_cb(btn_good, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_APPROVE_GOOD);

    lv_obj_t *btn_bad = create_pill_btn(s_p_approve_box, bw, bh, C_CORAL, "Chưa tốt", C_BG_DARK, nullptr, &f20);
    lv_obj_set_style_radius(btn_bad, 22, 0);
    lv_obj_align(btn_bad, LV_ALIGN_CENTER, bx, -6);
    lv_obj_add_event_cb(btn_bad, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_APPROVE_BAD);

    lv_obj_t *btn_skip = create_pill_btn(s_p_approve_box, 150, 38, C_CARD_SOFT, "Bỏ qua", C_CREAM);
    lv_obj_align(btn_skip, LV_ALIGN_CENTER, 0, 46);
    lv_obj_add_event_cb(btn_skip, on_parent_approve_cancel, LV_EVENT_CLICKED, nullptr);

    s_p_active_box = make_passthrough_layer(s_ptab_missions);
    lv_obj_add_flag(s_p_active_box, LV_OBJ_FLAG_HIDDEN);

    s_p_active_lbl = lv_label_create(s_p_active_box);
    lv_label_set_text(s_p_active_lbl, "");
    lv_obj_set_width(s_p_active_lbl, 236);
    lv_obj_set_style_text_align(s_p_active_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_p_active_lbl, &f20, 0);
    lv_obj_set_style_text_color(s_p_active_lbl, C_CREAM, 0);
    lv_obj_align(s_p_active_lbl, LV_ALIGN_CENTER, 0, -50);

    lv_obj_t *btn_af = create_pill_btn(s_p_active_box, bw, bh, C_MINT, "Xong sớm", C_BG_DARK, nullptr, &f20);
    lv_obj_set_style_radius(btn_af, 22, 0);
    lv_obj_align(btn_af, LV_ALIGN_CENTER, -bx, 24);
    lv_obj_add_event_cb(btn_af, on_parent_finish_active, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_ac = create_pill_btn(s_p_active_box, bw, bh, C_CORAL, "Hủy", C_BG_DARK, nullptr, &f20);
    lv_obj_set_style_radius(btn_ac, 22, 0);
    lv_obj_align(btn_ac, LV_ALIGN_CENTER, bx, 24);
    lv_obj_add_event_cb(btn_ac, on_parent_cancel_active, LV_EVENT_CLICKED, nullptr);

    s_p_launch_box = make_passthrough_layer(s_ptab_missions);

    const int gx[4] = {-bx, bx, -bx, bx};
    const int gy[4] = {-42, -42, 22, 22};
    const lv_color_t gc[4] = {C_PEACH, C_SKY, C_MINT, C_LAVENDER};
    for (int i = 0; i < MAX_MISSION_TASKS; i++) {
        s_p_launch_btns[i] = create_pill_btn(s_p_launch_box, bw, 58, gc[i], "", C_BG_DARK, &s_p_launch_lbls[i]);
        lv_obj_set_style_radius(s_p_launch_btns[i], 18, 0);
        lv_obj_set_width(s_p_launch_lbls[i], bw - 10);
        lv_label_set_long_mode(s_p_launch_lbls[i], LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(s_p_launch_lbls[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(s_p_launch_btns[i], LV_ALIGN_CENTER, gx[i], gy[i]);
        lv_obj_add_event_cb(s_p_launch_btns[i], on_parent_start_task, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    /* Tab 1: Wallet */
    s_ptab_wallet = make_tab_body(s_view_parent);
    lv_obj_add_flag(s_ptab_wallet, LV_OBJ_FLAG_HIDDEN);

    s_p_wallet_info = lv_label_create(s_ptab_wallet);
    lv_label_set_text(s_p_wallet_info, "");
    lv_obj_set_width(s_p_wallet_info, 236);
    lv_obj_set_style_text_align(s_p_wallet_info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_p_wallet_info, &f16, 0);
    lv_obj_set_style_text_color(s_p_wallet_info, C_CREAM, 0);
    lv_obj_align(s_p_wallet_info, LV_ALIGN_CENTER, 0, -50);

    lv_obj_t *btn_wp = create_pill_btn(s_ptab_wallet, bw, bh, C_MINT, "+1 Cà rốt", C_BG_DARK, nullptr, &f20);
    lv_obj_set_style_radius(btn_wp, 22, 0);
    lv_obj_align(btn_wp, LV_ALIGN_CENTER, -bx, 20);
    lv_obj_add_event_cb(btn_wp, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_WALLET_PLUS);

    lv_obj_t *btn_wm = create_pill_btn(s_ptab_wallet, bw, bh, C_CORAL, "-1 Cà rốt", C_BG_DARK, nullptr, &f20);
    lv_obj_set_style_radius(btn_wm, 22, 0);
    lv_obj_align(btn_wm, LV_ALIGN_CENTER, bx, 20);
    lv_obj_add_event_cb(btn_wm, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_WALLET_MINUS);

    /* Tab 2: System & OTA */
    s_ptab_system = make_tab_body(s_view_parent);
    lv_obj_add_flag(s_ptab_system, LV_OBJ_FLAG_HIDDEN);

    s_parent_info = lv_label_create(s_ptab_system);
    lv_label_set_text(s_parent_info, "");
    lv_obj_set_width(s_parent_info, 240);
    lv_label_set_long_mode(s_parent_info, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_parent_info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_parent_info, &f16, 0);
    lv_obj_set_style_text_color(s_parent_info, C_CREAM, 0);
    lv_obj_align(s_parent_info, LV_ALIGN_CENTER, 0, -42);

    lv_obj_t *btn_ota = create_pill_btn(s_ptab_system, 210, 56, C_PEACH, "Kiểm tra OTA", C_BG_DARK, nullptr, &f20);
    lv_obj_align(btn_ota, LV_ALIGN_CENTER, 0, 30);
    lv_obj_add_event_cb(btn_ota, on_parent_check_ota, LV_EVENT_CLICKED, nullptr);

    /* Bottom band of 3 big tab segments (run to the screen edge like the child halves) */
    const char *tab_names[3] = {"Việc", "Ví", "Máy"};
    const int tx0[3] = {-kCenter, -50, 54};
    const int tx1[3] = {-54, 50, kCenter};
    const int ly = kParentTabTop + 30;
    const int side_lx = (safe_half_width(ly) + 54) / 2 + 2;
    const int tlx[3] = {-side_lx, 0, side_lx};
    for (int i = 0; i < 3; i++) {
        s_pbtn_tab[i] = create_segment_btn(s_view_parent, tx0[i], kParentTabTop, tx1[i], kCenter, C_CARD_SOFT, 22);
        seg_label(s_pbtn_tab[i], tx0[i], kParentTabTop, tx1[i], kCenter, tlx[i], ly, tab_names[i], &f20, C_CREAM);
        lv_obj_add_event_cb(s_pbtn_tab[i], on_parent_tab_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    select_parent_tab(0);
}

void refresh_parent_screen_content(const app_state_snapshot_t &snap)
{
    if (snap.pending_run.pending) {
        lv_obj_clear_flag(s_p_approve_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_p_active_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_p_launch_box, LV_OBJ_FLAG_HIDDEN);
        char buf[96];
        snprintf(buf, sizeof(buf), "Chờ duyệt: %s", snap.pending_run.task_name);
        lv_label_set_text(s_p_approve_lbl, buf);
        char gbuf[24];
        snprintf(gbuf, sizeof(gbuf), "Tốt (+%d)", snap.pending_run.reward_carrots);
        lv_label_set_text(s_p_approve_good_lbl, gbuf);
    } else if (snap.active_run.active) {
        lv_obj_add_flag(s_p_approve_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_p_active_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_p_launch_box, LV_OBJ_FLAG_HIDDEN);
        int rem = snap.active_run.remaining_sec;
        char buf[96];
        snprintf(buf, sizeof(buf), "%s\nCòn lại: %02d:%02d", snap.active_run.task_name, rem / 60, rem % 60);
        lv_label_set_text(s_p_active_lbl, buf);
    } else {
        lv_obj_add_flag(s_p_approve_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_p_active_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_p_launch_box, LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < MAX_MISSION_TASKS; i++) {
            if (i < snap.task_count && snap.tasks[i].enabled) {
                utf8_copy(s_p_launch_ids[i], sizeof(s_p_launch_ids[i]), snap.tasks[i].id);
                lv_label_set_text(s_p_launch_lbls[i], snap.tasks[i].name);
                lv_obj_clear_flag(s_p_launch_btns[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                s_p_launch_ids[i][0] = '\0';
                lv_obj_add_flag(s_p_launch_btns[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    char wbuf[160];
    snprintf(wbuf, sizeof(wbuf),
             "Cà rốt: %d • Sao: %d/%d\n"
             "Lượt nghe: %d/%d • %s",
             snap.wallet.carrots, snap.wallet.stars,
             snap.wallet.stars_per_carrot > 0 ? snap.wallet.stars_per_carrot : 5,
             snap.wallet.turns_used_today,
             snap.wallet.daily_listening_cap > 0 ? snap.wallet.daily_listening_cap : 6,
             snap.wallet.onboarding_active ? "Làm quen" : "Thường");
    lv_label_set_text(s_p_wallet_info, wbuf);

    int loc_h = -1, loc_m = -1;
    day_slot_t slot = time_of_day_current_slot(&snap.cfg.day_slots, &loc_h, &loc_m);
    const day_slot_info_t *sinfo = time_of_day_slot_info(slot);
    char tline[36];
    if (loc_h >= 0 && loc_m >= 0) snprintf(tline, sizeof(tline), "%02d:%02d %s", loc_h, loc_m, sinfo->vn_label);
    else snprintf(tline, sizeof(tline), "Chưa đồng bộ");

    char sbuf[256];
    snprintf(sbuf, sizeof(sbuf),
             "v%s (%s) • %s\n"
             "IP: %s (%d dBm)\n"
             "Âm lượng: %d%% • Xoay: %d° • %s",
             STORY_PAL_APP_VERSION,
             snap.ota_valid_marked ? "OTA OK" : "Chờ",
             tline,
             snap.wifi_connected ? snap.ip_str : "—",
             snap.rssi,
             snap.current_volume,
             snap.cfg.screen_rotation,
             snap.backend_ok ? "Sẵn sàng" : "Mất kết nối");
    lv_label_set_text(s_parent_info, sbuf);

    if (s_hold_action == HOLD_NONE) {
        if (s_parent_active_tab == 1 || (s_parent_active_tab == 0 && snap.pending_run.pending)) {
            if (snap.cfg.parent_confirm_hold_ms > 0) {
                char hbuf[56];
                snprintf(hbuf, sizeof(hbuf), "Giữ %.1fs xác nhận • Quẹt phải",
                         (float)snap.cfg.parent_confirm_hold_ms / 1000.0f);
                lv_label_set_text(s_parent_hold_hint, hbuf);
            } else {
                lv_label_set_text(s_parent_hold_hint, "Chạm xác nhận • Quẹt phải về");
            }
        } else {
            lv_label_set_text(s_parent_hold_hint, "Quẹt phải để về Bé Thỏ");
        }
        lv_obj_set_style_text_color(s_parent_hold_hint, C_MUTED, 0);
    }
}

/* ---- 30 ms Gesture, Touch-Follow & Hold Confirmation Ring Timer ---- */

void gesture_hold_tick_cb(lv_timer_t *)
{
    int64_t now = esp_timer_get_time();

    lv_indev_t *indev = lv_indev_get_next(nullptr);
    while (indev && lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) {
        indev = lv_indev_get_next(indev);
    }
    if (indev) {
        lv_indev_state_t st = lv_indev_get_state(indev);
        lv_point_t pt = {};
        lv_indev_get_point(indev, &pt);

        if (st == LV_INDEV_STATE_PRESSED) {
            /* Any physical touch resets the idle sleep countdown */
            app_state_touch_activity();

            /* Touch-follow gaze on the bunny face! */
            app_mode_t cur_m = app_state_get_mode();
            if (cur_m != APP_MODE_PARENT_HOME && cur_m != APP_MODE_OTA) {
                float gx = (float)(pt.x - kCenter) / 10.0f;
                float gy = (float)(pt.y - kCenter) / 14.0f;
                if (gx > 14.0f) gx = 14.0f;
                if (gx < -14.0f) gx = -14.0f;
                if (gy > 9.0f) gy = 9.0f;
                if (gy < -10.0f) gy = -10.0f;
                s_touch_gaze_x = gx;
                s_touch_gaze_y = gy;
                s_touch_gaze_until_us = now + 1300000LL; /* follow touch for 1.3s */
            }

            if (!s_touch_down) {
                s_touch_down = true;
                s_swipe_handled = false;
                s_touch_start_x = pt.x;
                s_touch_start_y = pt.y;
            } else if (!s_swipe_handled) {
                int32_t dx = pt.x - s_touch_start_x;
                int32_t dy = pt.y - s_touch_start_y;
                int32_t adx = abs(dx);
                int32_t ady = abs(dy);

                if (adx > 20 || ady > 20) s_touch_moved = true; /* no long-press talk while dragging */

                /* Any clear drag (either axis) suppresses the tap that its release would send. */
                if (adx >= kSwipeSuppressDx || ady >= kSwipeSuppressDx) {
                    s_swipe_suppress_until_us = now + kSwipeSuppressUs;
                    if (s_hold_action != HOLD_NONE) cancel_parent_hold();
                }

                app_mode_t cur = app_state_get_mode();
                bool story_gestures = (cur == APP_MODE_PLAYING && !switch_confirm_is_open());

                if (story_gestures && ady >= kSwipeMinDx && ady * 10 > adx * 13) {
                    /* Story: swipe up = louder, swipe down = quieter */
                    s_swipe_handled = true;
                    s_swipe_suppress_until_us = now + kSwipeSuppressUs;
                    wake_brightness();
                    adjust_volume_with_flash(dy < 0 ? 12 : -12);
                } else if (adx >= kSwipeMinDx && adx * 10 > ady * 13) {
                    s_swipe_handled = true;
                    s_swipe_suppress_until_us = now + kSwipeSuppressUs;
                    wake_brightness();
                    if (story_gestures) {
                        /* Story: swipe left = next story, swipe right = previous story.
                         * Both go through the free-preview / 1-carrot confirm rule. */
                        if (now - s_last_tap_us >= kTapDebounceUs) {
                            s_last_tap_us = now;
                            request_story_switch(dx > 0);
                        }
                    } else if (cur == APP_MODE_PLAYING) {
                        /* confirm prompt open: swipes do nothing */
                    } else if (dx < 0) {
                        if (cur == APP_MODE_IDLE || cur == APP_MODE_SLEEP ||
                            cur == APP_MODE_TASK_PENDING || cur == APP_MODE_TASK_ACTIVE ||
                            cur == APP_MODE_NO_CARROTS || cur == APP_MODE_REJECT) {
                            open_parent_screen(cur);
                        }
                    } else if (cur == APP_MODE_PARENT_HOME) {
                        close_parent_screen();
                    }
                }
            }
        } else {
            s_touch_down = false;
            s_swipe_handled = false;
        }
    }

    /* Press-and-hold filling confirmation ring on Parent screen */
    if (s_hold_action != HOLD_NONE && !s_hold_fired) {
        if (app_state_get_mode() != APP_MODE_PARENT_HOME) {
            cancel_parent_hold();
            return;
        }
        device_config_t cfg;
        app_state_get_config(&cfg);
        int hold_ms = cfg.parent_confirm_hold_ms > 0 ? cfg.parent_confirm_hold_ms : 1500;
        int64_t elapsed_ms = (now - s_hold_start_us) / 1000LL;
        int pct = (int)((elapsed_ms * 100LL) / hold_ms);
        if (pct > 100) pct = 100;

        bool positive = (s_hold_action == HOLD_APPROVE_GOOD || s_hold_action == HOLD_WALLET_PLUS);
        lv_obj_set_style_arc_width(s_ring_arc, 12, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_ring_arc, positive ? C_MINT : C_CORAL, LV_PART_INDICATOR);
        int sweep = (pct * 360) / 100;
        if (sweep < 8) sweep = 8;
        lv_arc_set_angles(s_ring_arc, 270, (270 + sweep) % 360);

        char hbuf[48];
        snprintf(hbuf, sizeof(hbuf), "Đang giữ xác nhận... %d%%", pct);
        lv_label_set_text(s_parent_hold_hint, hbuf);
        lv_obj_set_style_text_color(s_parent_hold_hint, positive ? C_MINT : C_CORAL, 0);

        if (elapsed_ms >= hold_ms) {
            HoldAction act = s_hold_action;
            s_hold_fired = true;
            cancel_parent_hold();
            execute_hold_action(act);
        }
    }
}

/* ---- 25 FPS (40 ms) Face Animation & State Machine Tick ---- */

void hide_all_props(void)
{
    lv_obj_add_flag(s_prop_zzz, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < 3; i++) lv_obj_add_flag(s_prop_dots[i], LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_prop_eat_carrot, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_prop_brush, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < 5; i++) lv_obj_add_flag(s_prop_sparkles[i], LV_OBJ_FLAG_HIDDEN);
}

void set_eyes(face_eye_t el, face_eye_t er)
{
    if (!s_assets_ready) return;
    if (el != s_last_eye_l) {
        s_last_eye_l = el;
        lv_image_set_src(s_eye_l, &s_eyes_dsc[el]);
    }
    if (er != s_last_eye_r) {
        s_last_eye_r = er;
        lv_image_set_src(s_eye_r, &s_eyes_dsc[er]);
    }
}

void set_mouth(face_mouth_t m)
{
    if (!s_assets_ready) return;
    if (m != s_last_mouth) {
        s_last_mouth = m;
        lv_image_set_src(s_mouth, &s_mouths_dsc[m]);
    }
}

face_mouth_t mouth_from_speak_level(uint8_t lvl)
{
    if (lvl < 10) return FACE_MOUTH_SMILE;
    if (lvl < 32) return FACE_MOUTH_OPEN_SMALL;
    if (lvl < 62) return FACE_MOUTH_OPEN_MED;
    return FACE_MOUTH_OPEN_BIG;
}

void ui_tick_cb(lv_timer_t *)
{
    int64_t now = esp_timer_get_time();
    bool audio_active = audio_player_is_active();
    app_state_tick_sleep_timer(now, audio_active);

    static app_state_snapshot_t snap;
    app_state_get(&snap);
    s_anim_tick++;

    /* Apply live hardware display + touch rotation whenever config changes */
    if (snap.cfg.screen_rotation != s_applied_rotation) {
        if (bsp_display_set_rotation_deg(snap.cfg.screen_rotation) == ESP_OK) {
            s_applied_rotation = snap.cfg.screen_rotation;
            s_touch_down = false;
            s_swipe_handled = false;
            s_touch_gaze_until_us = 0;
            if (s_hold_action != HOLD_NONE) cancel_parent_hold();
        }
    }

    int loc_h = -1, loc_m = -1;
    day_slot_t slot = time_of_day_current_slot(&snap.cfg.day_slots, &loc_h, &loc_m);
    const day_slot_info_t *sinfo = time_of_day_slot_info(slot);

    /* Mode transition bookkeeping */
    if (snap.mode != s_last_mode) {
        s_last_mode = snap.mode;
        s_mode_entered_us = now;
        if (snap.mode != APP_MODE_PARENT_HOME) cancel_parent_hold();
        if (snap.mode == APP_MODE_PLAYING && s_hint_shown < kHintTimes) {
            s_hint_until_us = now + kHintUs;
            s_hint_shown++;
            save_hint_count();
        } else if (snap.mode != APP_MODE_PLAYING) {
            s_hint_until_us = 0;
        }
        if (snap.mode == APP_MODE_PARENT_HOME) {
            lv_obj_add_flag(s_face_layer, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_view_ota, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(s_view_parent, LV_OBJ_FLAG_HIDDEN);
            refresh_parent_screen_content(snap);
        } else if (snap.mode == APP_MODE_OTA) {
            lv_obj_add_flag(s_face_layer, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_view_parent, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(s_view_ota, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_view_parent, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_view_ota, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(s_face_layer, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* Connectivity indicator dot inside top safe rim */
    lv_color_t dot_c = snap.backend_ok ? C_MINT : (snap.wifi_connected ? C_PEACH : C_CORAL);
    lv_obj_set_style_bg_color(s_status_dot, dot_c, 0);

    /* Floating notice pill */
    if (snap.notice_text[0] && now < snap.notice_until_us) {
        lv_label_set_text(s_notice_lbl, snap.notice_text);
        lv_obj_clear_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_notice_pill);
    } else {
        lv_obj_add_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);
    }

    /* Story-switch lower-half overlay */
    bool switch_open = (snap.mode == APP_MODE_PLAYING && snap.story_turn.switch_confirm_open);
    if (switch_open) {
        if (lv_obj_has_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN)) {
            char wbuf[48];
            snprintf(wbuf, sizeof(wbuf), "Tốn 1 cà rốt • còn %d", snap.wallet.carrots);
            lv_label_set_text(s_switch_wallet_lbl, wbuf);
            lv_obj_clear_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_switch_modal);
            lv_obj_move_foreground(s_ring_arc); /* progress ring frames the halves */
            s_switch_opened_us = now;
            s_hint_until_us = 0;
        }
    } else if (!lv_obj_has_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN);
    }

    /* Update wallet pill text only when changed */
    int spc = snap.wallet.stars_per_carrot > 0 ? snap.wallet.stars_per_carrot : 5;
    if (snap.wallet.carrots != s_last_wallet_c || snap.wallet.stars != s_last_wallet_s || spc != s_last_wallet_spc) {
        s_last_wallet_c = snap.wallet.carrots;
        s_last_wallet_s = snap.wallet.stars;
        s_last_wallet_spc = spc;
        char cb[16], sb[28];
        snprintf(cb, sizeof(cb), "%d", snap.wallet.carrots);
        snprintf(sb, sizeof(sb), "%d/%d", snap.wallet.stars, spc);
        lv_label_set_text(s_wallet_carrots_lbl, cb);
        lv_label_set_text(s_wallet_stars_lbl, sb);
    }

    /* ---- Non-Face Modes: Parent Screen & OTA ---- */
    if (snap.mode == APP_MODE_PARENT_HOME) {
        lv_obj_clear_flag(s_ring_arc, LV_OBJ_FLAG_HIDDEN);
        apply_brightness(kBrightNormal);
        apply_screen_bg(kDarkParentHex);
        lv_obj_set_style_arc_color(s_ring_arc, C_CARD, LV_PART_MAIN);
        if (s_hold_action == HOLD_NONE) {
            lv_obj_set_style_arc_width(s_ring_arc, 8, LV_PART_INDICATOR);
            lv_arc_set_angles(s_ring_arc, 0, 0);
        }
        if (s_anim_tick % 10 == 0) refresh_parent_screen_content(snap);
        return;
    }

    if (snap.mode == APP_MODE_OTA) {
        lv_obj_clear_flag(s_ring_arc, LV_OBJ_FLAG_HIDDEN);
        apply_brightness(kBrightNormal);
        apply_screen_bg(0x1A1D3A);
        lv_obj_set_style_arc_color(s_ring_arc, C_CARD, LV_PART_MAIN);
        lv_obj_set_style_arc_color(s_ring_arc, C_SKY, LV_PART_INDICATOR);
        int sweep = (int)snap.ota_progress_pct * 360 / 100;
        lv_arc_set_angles(s_ring_arc, 270, (270 + (sweep > 0 ? sweep : 4)) % 360);
        char pbuf[16], vbuf[64];
        snprintf(pbuf, sizeof(pbuf), "%u%%", (unsigned)snap.ota_progress_pct);
        snprintf(vbuf, sizeof(vbuf), "Đang tải v%s...", snap.ota_target_ver[0] ? snap.ota_target_ver : "mới");
        lv_label_set_text(s_ota_pct_lbl, pbuf);
        lv_label_set_text(s_ota_ver_lbl, vbuf);
        return;
    }

    /* ---- Full-Screen Bunny Face Animation (25 FPS) ---- */
    lv_obj_set_style_arc_color(s_ring_arc, lv_color_hex(0xE8D8C6), LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring_arc, 7, LV_PART_INDICATOR);

    uint8_t speak_lvl = app_state_get_speak_level();
    sleep_activity_t act = {};
    act.mode = snap.mode;
    act.audio_active = audio_active;
    act.active_task = snap.active_run.active;
    act.pending_task = snap.pending_run.pending;
    act.switch_confirm_open = snap.story_turn.switch_confirm_open;

    face_visual_kind_t face_vis = sleep_policy_select_face(&act, slot, snap.play_paused);
    bool is_sleeping_face = (face_vis == FACE_VISUAL_SLEEPING);
    bool is_talking_face = (face_vis == FACE_VISUAL_TALKING_NIGHT || face_vis == FACE_VISUAL_TALKING_DAY);

    /* Fur colour by time of day & activity (clean solid fur, no busy scenery) */
    uint32_t fur_hex = kFurDayHex;
    if (is_sleeping_face) {
        fur_hex = kFurNightHex;
    } else if (face_vis == FACE_VISUAL_TALKING_NIGHT ||
               (face_vis == FACE_VISUAL_IDLE_AWAKE &&
                (slot == DAY_SLOT_EVENING || slot == DAY_SLOT_NIGHT))) {
        fur_hex = kFurEveningHex;
    }
    apply_screen_bg(fur_hex);

    /* Backlight dimming */
    if (is_sleeping_face && snap.mode == APP_MODE_SLEEP) {
        apply_brightness(sinfo->sleep_brightness);
    } else if (is_talking_face && snap.mode == APP_MODE_PLAYING) {
        bool dim = !snap.play_paused && !switch_open &&
                   (now - snap.last_touch_us) >= kAutoDimAfterUs &&
                   (now - snap.play_started_us) >= kAutoDimAfterUs;
        apply_brightness(dim ? kBrightDimPlay : kBrightNormal);
    } else {
        apply_brightness(kBrightNormal);
    }

    /* Base expression per state */
    face_eye_t eye_l = FACE_EYE_OPEN;
    face_eye_t eye_r = FACE_EYE_OPEN;
    face_mouth_t mouth = FACE_MOUTH_SMILE;
    int blush_opa = 185; /* ~72% soft pink blush */
    bool allow_blink = true;
    bool allow_glance = true;
    float forced_gx = 0.0f;
    float forced_gy = 0.0f;
    bool use_forced_gaze = false;
    int breath_dy = 0;

    hide_all_props();
    lv_obj_add_flag(s_chin_wallet, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_chin_timer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_chin_done_btn, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_top_caption, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_home_seg, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_play_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_face_dots, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_mouth, LV_OBJ_FLAG_HIDDEN);
    if (now >= s_flash_until_us) lv_obj_add_flag(s_flash, LV_OBJ_FLAG_HIDDEN);

    /* Paused story -> big Nói | Đổi halves (the confirm prompt takes priority) */
    bool paused_ui = (snap.mode == APP_MODE_PLAYING && snap.play_paused && !switch_open);
    if (paused_ui) {
        lv_obj_clear_flag(s_pause_layer, LV_OBJ_FLAG_HIDDEN);
        bool notice_up = !lv_obj_has_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);
        if (notice_up) lv_obj_add_flag(s_resume_pill, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_clear_flag(s_resume_pill, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_pause_layer, LV_OBJ_FLAG_HIDDEN);
    }
    bool compact_face = switch_open || paused_ui;
    int face_dy = (snap.mode == APP_MODE_TASK_ACTIVE || snap.mode == APP_MODE_NO_CARROTS) ? kTaskFaceDy : 0;

    if (is_sleeping_face) {
        lv_obj_add_flag(s_ring_arc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_face_dots, LV_OBJ_FLAG_HIDDEN);

        eye_l = eye_r = FACE_EYE_CLOSED;
        blush_opa = 120;
        allow_blink = false;
        allow_glance = false;
        /* Slow gentle sleep breathing + floating zZz */
        breath_dy = (int)(3.0f * sinf((float)s_anim_tick * 0.06f));
        lv_obj_clear_flag(s_prop_zzz, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(s_prop_zzz, LV_ALIGN_CENTER, 76, -78 - ((s_anim_tick / 12) % 3) * 4);
    } else if (face_vis == FACE_VISUAL_IDLE_AWAKE) {
        lv_obj_add_flag(s_ring_arc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_face_dots, LV_OBJ_FLAG_HIDDEN);

        if (slot == DAY_SLOT_MORNING) {
            eye_l = eye_r = FACE_EYE_WIDE;
            blush_opa = 205;
        } else if (slot == DAY_SLOT_EVENING || slot == DAY_SLOT_NIGHT) {
            eye_l = eye_r = FACE_EYE_HALF;
            blush_opa = 160;
        } else {
            eye_l = eye_r = FACE_EYE_OPEN;
        }
        lv_obj_align(s_chin_wallet, LV_ALIGN_CENTER, 0, 102);
        lv_obj_clear_flag(s_chin_wallet, LV_OBJ_FLAG_HIDDEN);
        if (!snap.backend_ok) {
            lv_label_set_text(s_chin_caption, snap.wifi_connected ? "Đang nối máy chủ..." : "Đang nối Wi-Fi...");
            lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 74);
            lv_obj_clear_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        lv_obj_clear_flag(s_ring_arc, LV_OBJ_FLAG_HIDDEN);
    }

    if (is_talking_face) {
        eye_l = eye_r = (face_vis == FACE_VISUAL_TALKING_NIGHT) ? FACE_EYE_HALF : FACE_EYE_OPEN;
        mouth = snap.play_paused ? FACE_MOUTH_SMILE : mouth_from_speak_level(speak_lvl);
        blush_opa = (face_vis == FACE_VISUAL_TALKING_NIGHT) ? 170 : 195;
        lv_obj_set_style_arc_color(s_ring_arc, C_PEACH, LV_PART_INDICATOR);
        int sweep = (int)snap.play_progress_pct * 360 / 100;
        lv_arc_set_angles(s_ring_arc, 270, (270 + (sweep > 0 ? sweep : 4)) % 360);

        if (compact_face) {
            lv_obj_add_flag(s_mouth, LV_OBJ_FLAG_HIDDEN);
            use_forced_gaze = true;
            forced_gx = 0.0f;
            forced_gy = 5.0f; /* look down at the two big choices */
        } else if (snap.mode == APP_MODE_PLAYING && now < s_hint_until_us) {
            lv_obj_add_flag(s_mouth, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(s_play_hint, LV_OBJ_FLAG_HIDDEN);
        } else if (snap.story_title[0]) {
            lv_label_set_text(s_chin_caption, snap.story_title);
            lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 108);
            lv_obj_clear_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
        }
    } else if (snap.mode == APP_MODE_LISTENING) {
        eye_l = eye_r = FACE_EYE_WIDE;
        mouth = FACE_MOUTH_OH;
        blush_opa = 200;
        allow_glance = false;
        int sweep = 36 + (int)snap.mic_level * 324 / 100;
        int start = (270 - sweep / 2 + 360) % 360;
        lv_obj_set_style_arc_color(s_ring_arc, (s_anim_tick / 10) % 2 ? C_MINT : C_SKY, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, start, (start + sweep) % 360);
        lv_label_set_text(s_chin_caption, "Thỏ đang nghe...");
        lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 106);
        lv_obj_clear_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
    } else if (snap.mode == APP_MODE_THINKING) {
        eye_l = eye_r = FACE_EYE_LOOK_UP;
        allow_glance = false;
        use_forced_gaze = true;
        forced_gx = 4.0f * sinf((float)s_anim_tick * 0.12f);
        forced_gy = -6.0f;
        int ang = (s_anim_tick * 8) % 360;
        lv_obj_set_style_arc_color(s_ring_arc, C_LAVENDER, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, ang, (ang + 110) % 360);
        int active_dot = (s_anim_tick / 7) % 3;
        for (int i = 0; i < 3; i++) {
            lv_obj_clear_flag(s_prop_dots[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_align(s_prop_dots[i], LV_ALIGN_CENTER, 56 + i * 16, -82 - (i == active_dot ? 5 : 0));
        }
        lv_label_set_text(s_chin_caption, "Đợi Thỏ xíu...");
        lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 106);
        lv_obj_clear_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
    } else if (snap.mode == APP_MODE_REJECT) {
        eye_l = FACE_EYE_SAD_L;
        eye_r = FACE_EYE_SAD_R;
        mouth = (speak_lvl > 0) ? mouth_from_speak_level(speak_lvl) : FACE_MOUTH_SMILE;
        lv_obj_set_style_arc_color(s_ring_arc, C_CORAL, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, 0, 360);
        lv_label_set_text(s_chin_caption, "Chỉ kể chuyện cổ tích thôi nè!");
        lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 106);
        lv_obj_clear_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
    } else if (snap.mode == APP_MODE_TASK_ACTIVE) {
        int dur = snap.active_run.duration_sec > 0 ? snap.active_run.duration_sec : 60;
        int rem = snap.active_run.remaining_sec;
        if (rem < 0) rem = 0;
        if (rem > dur) rem = dur;
        bool warn5 = (dur > 300 && rem <= 300);

        lv_color_t rc = warn5 ? C_PEACH : (snap.active_run.icon == TASK_ICON_BRUSH ? C_SKY : C_MINT);
        lv_obj_set_style_arc_color(s_ring_arc, rc, LV_PART_INDICATOR);
        int sweep = (rem * 360) / dur;
        if (sweep < 6 && rem > 0) sweep = 6;
        lv_arc_set_angles(s_ring_arc, 270, (270 + sweep) % 360);

        if (snap.active_run.icon == TASK_ICON_EAT) {
            eye_l = eye_r = ((s_anim_tick / 14) % 3 == 0) ? FACE_EYE_HAPPY : FACE_EYE_OPEN;
            mouth = ((s_anim_tick / 6) % 2 == 0) ? FACE_MOUTH_CHEW_1 : FACE_MOUTH_CHEW_2;
            lv_obj_clear_flag(s_prop_eat_carrot, LV_OBJ_FLAG_HIDDEN);
            lv_obj_align(s_prop_eat_carrot, LV_ALIGN_CENTER, 58, 16 - ((s_anim_tick / 6) % 2) * 5);
        } else if (snap.active_run.icon == TASK_ICON_BRUSH) {
            eye_l = eye_r = FACE_EYE_HAPPY;
            allow_blink = false;
            mouth = ((s_anim_tick / 5) % 2 == 0) ? FACE_MOUTH_FOAM_1 : FACE_MOUTH_FOAM_2;
            lv_obj_clear_flag(s_prop_brush, LV_OBJ_FLAG_HIDDEN);
            int bx = (int)(12.0f * sinf((float)s_anim_tick * 0.45f));
            lv_obj_align(s_prop_brush, LV_ALIGN_CENTER, 16 + bx, 44 + face_dy);
        } else if (snap.active_run.icon == TASK_ICON_TIDY) {
            eye_l = FACE_EYE_DETERMINED_L;
            eye_r = FACE_EYE_DETERMINED_R;
            mouth = FACE_MOUTH_SMILE;
        } else {
            /* Bedtime mission */
            eye_l = eye_r = FACE_EYE_HALF;
            mouth = FACE_MOUTH_SMILE;
            lv_obj_clear_flag(s_prop_zzz, LV_OBJ_FLAG_HIDDEN);
            lv_obj_align(s_prop_zzz, LV_ALIGN_CENTER, 90, -70 + face_dy - ((s_anim_tick / 12) % 3) * 4);
        }

        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", rem / 60, rem % 60);
        lv_label_set_text(s_chin_timer, tbuf);
        lv_obj_set_style_text_color(s_chin_timer, warn5 ? C_ORANGE : C_INK, 0);
        lv_obj_clear_flag(s_chin_timer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_chin_done_btn, LV_OBJ_FLAG_HIDDEN);
    } else if (snap.mode == APP_MODE_TASK_PENDING) {
        eye_l = eye_r = FACE_EYE_LOOK_UP;
        lv_obj_set_style_arc_color(s_ring_arc, (s_anim_tick / 12) % 2 ? C_LAVENDER : C_PEACH, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, 0, 360);
        int active_dot = (s_anim_tick / 8) % 3;
        for (int i = 0; i < 3; i++) {
            lv_obj_clear_flag(s_prop_dots[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_align(s_prop_dots[i], LV_ALIGN_CENTER, 56 + i * 16, -82 - (i == active_dot ? 5 : 0));
        }
        lv_label_set_text(s_chin_caption, "Chờ bố mẹ duyệt • Quẹt trái");
        lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 102);
        lv_obj_clear_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_face_dots, LV_OBJ_FLAG_HIDDEN);
    } else if (snap.mode == APP_MODE_TASK_RESULT) {
        if (snap.result_view.is_good) {
            eye_l = eye_r = FACE_EYE_HAPPY;
            mouth = FACE_MOUTH_BIG_SMILE;
            blush_opa = 255;
            allow_blink = false;
            allow_glance = false;
            lv_obj_set_style_arc_color(s_ring_arc, C_GOLD, LV_PART_INDICATOR);
            lv_arc_set_angles(s_ring_arc, 0, 360);
            int sp_phase = (s_anim_tick / 6) % 2;
            for (int i = 0; i < 5; i++) {
                lv_obj_clear_flag(s_prop_sparkles[i], LV_OBJ_FLAG_HIDDEN);
                lv_image_set_src(s_prop_sparkles[i], ((i + sp_phase) % 2 == 0) ? &s_sparkle_lg_dsc : &s_sparkle_sm_dsc);
            }
            char cbuf[64];
            snprintf(cbuf, sizeof(cbuf), "Giỏi quá! +%d cà rốt!",
                     snap.result_view.carrots_delta > 0 ? snap.result_view.carrots_delta : 1);
            lv_label_set_text(s_chin_caption, cbuf);
        } else {
            /* Encouragement: soft sad eyes & frown first 2.2s, then warm comforting smile */
            bool warmed_up = (now - s_mode_entered_us) >= 2200000LL;
            eye_l = warmed_up ? FACE_EYE_OPEN : FACE_EYE_SAD_L;
            eye_r = warmed_up ? FACE_EYE_OPEN : FACE_EYE_SAD_R;
            mouth = warmed_up ? FACE_MOUTH_SMILE : FACE_MOUTH_SOFT_SAD;
            blush_opa = warmed_up ? 190 : 135;
            lv_obj_set_style_arc_color(s_ring_arc, C_PINK, LV_PART_INDICATOR);
            lv_arc_set_angles(s_ring_arc, 0, 360);
            lv_label_set_text(s_chin_caption, "Lần sau mình cố nhé!");
        }
        lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 106);
        lv_obj_clear_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
    } else if (snap.mode == APP_MODE_NO_CARROTS) {
        eye_l = FACE_EYE_SAD_L;
        eye_r = FACE_EYE_SAD_R;
        mouth = (speak_lvl > 0) ? mouth_from_speak_level(speak_lvl) : FACE_MOUTH_SOFT_SAD;
        blush_opa = 140;
        lv_obj_set_style_arc_color(s_ring_arc, C_CORAL, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, 0, 360);
        bool is_cap = (strcmp(snap.wallet.blocked_reason, "daily_cap") == 0);
        lv_label_set_text(s_top_caption, is_cap ? "Hôm nay đủ rồi!" : "Hết cà rốt rồi!");
        lv_obj_clear_flag(s_top_caption, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_home_seg, LV_OBJ_FLAG_HIDDEN);
    }

    /* Random realistic blink overlay (160ms: HALF -> CLOSED -> CLOSED -> HALF) */
    if (allow_blink) {
        if (s_next_blink_us == 0) {
            s_next_blink_us = now + (int64_t)rand_range(2400, 4800) * 1000LL;
        }
        if (s_blink_start_us == 0 && now >= s_next_blink_us) {
            s_blink_start_us = now;
            s_double_blink_queued = (rand_range(0, 99) < 16);
        }
        if (s_blink_start_us > 0) {
            int64_t b_ms = (now - s_blink_start_us) / 1000LL;
            if (b_ms < 40) {
                eye_l = eye_r = FACE_EYE_HALF;
            } else if (b_ms < 120) {
                eye_l = eye_r = FACE_EYE_CLOSED;
            } else if (b_ms < 160) {
                eye_l = eye_r = FACE_EYE_HALF;
            } else {
                s_blink_start_us = 0;
                s_next_blink_us = now + (s_double_blink_queued
                                             ? 180000LL
                                             : (int64_t)rand_range(2600, 5400) * 1000LL);
                s_double_blink_queued = false;
            }
        }
    }

    /* Smooth Eye Gaze (Touch-follow > Forced > Idle random glance) */
    float target_gx = 0.0f;
    float target_gy = 0.0f;
    if (use_forced_gaze) {
        target_gx = forced_gx;
        target_gy = forced_gy;
    } else if (now < s_touch_gaze_until_us && allow_glance) {
        target_gx = s_touch_gaze_x;
        target_gy = s_touch_gaze_y;
    } else if (allow_glance) {
        if (s_next_glance_us == 0) {
            s_next_glance_us = now + (int64_t)rand_range(3000, 6000) * 1000LL;
        }
        if (now >= s_next_glance_us && now >= s_glance_end_us) {
            s_glance_target_x = (float)rand_range(-11, 11);
            s_glance_target_y = (float)rand_range(-4, 4);
            s_glance_end_us = now + (int64_t)rand_range(1100, 1900) * 1000LL;
            s_next_glance_us = s_glance_end_us + (int64_t)rand_range(2600, 5600) * 1000LL;
        }
        if (now < s_glance_end_us) {
            target_gx = s_glance_target_x;
            target_gy = s_glance_target_y;
        }
    }
    s_gaze_cur_x += (target_gx - s_gaze_cur_x) * 0.28f;
    s_gaze_cur_y += (target_gy - s_gaze_cur_y) * 0.28f;

    /* Cute random nose twitch */
    int nose_dy = 0;
    if (!is_sleeping_face) {
        if (s_next_nose_twitch_us == 0) {
            s_next_nose_twitch_us = now + (int64_t)rand_range(4000, 8500) * 1000LL;
        }
        if (s_nose_twitch_start_us == 0 && now >= s_next_nose_twitch_us) {
            s_nose_twitch_start_us = now;
        }
        if (s_nose_twitch_start_us > 0) {
            int64_t nt_ms = (now - s_nose_twitch_start_us) / 1000LL;
            if (nt_ms < 60) nose_dy = -3;
            else if (nt_ms < 120) nose_dy = 1;
            else if (nt_ms < 180) nose_dy = -2;
            else {
                s_nose_twitch_start_us = 0;
                s_next_nose_twitch_us = now + (int64_t)rand_range(4500, 9500) * 1000LL;
            }
        }
    }

    /* Apply face sprites & positions cleanly */
    set_eyes(eye_l, eye_r);
    set_mouth(mouth);

    int eye_base_y = (compact_face ? kCompactEyeY : -26 + face_dy) + breath_dy;
    int gx_i = (int)lroundf(s_gaze_cur_x);
    int gy_i = (int)lroundf(s_gaze_cur_y) + eye_base_y;
    if (gx_i != s_last_eye_gx || gy_i != s_last_eye_gy) {
        s_last_eye_gx = gx_i;
        s_last_eye_gy = gy_i;
        lv_obj_align(s_eye_l, LV_ALIGN_CENTER, -56 + gx_i, gy_i);
        lv_obj_align(s_eye_r, LV_ALIGN_CENTER, 56 + gx_i, gy_i);
    }

    int ny_i = (compact_face ? -2 : 4 + face_dy) + breath_dy + nose_dy;
    int my_i = 34 + face_dy + breath_dy;
    if (ny_i != s_last_nose_y || my_i != s_last_mouth_y) {
        s_last_nose_y = ny_i;
        s_last_mouth_y = my_i;
        lv_obj_align(s_nose, LV_ALIGN_CENTER, 0, ny_i);
        lv_obj_align(s_mouth, LV_ALIGN_CENTER, 0, my_i);
        int cy_cheek = (compact_face ? 4 : 18 + face_dy) + breath_dy;
        lv_obj_align(s_blush_l, LV_ALIGN_CENTER, -78, cy_cheek);
        lv_obj_align(s_blush_r, LV_ALIGN_CENTER, 78, cy_cheek);
        lv_obj_align(s_whisk_l, LV_ALIGN_CENTER, -108, cy_cheek - 2);
        lv_obj_align(s_whisk_r, LV_ALIGN_CENTER, 108, cy_cheek - 2);
    }

    if (blush_opa != s_last_blush_opa) {
        s_last_blush_opa = blush_opa;
        lv_obj_set_style_image_opa(s_blush_l, (lv_opa_t)blush_opa, 0);
        lv_obj_set_style_image_opa(s_blush_r, (lv_opa_t)blush_opa, 0);
    }
}

} // namespace

void ui_init(void)
{
    s_rng ^= (uint32_t)(esp_timer_get_time() & 0xFFFFFFFFU);
    init_face_assets();

    f16 = font_vn_16;
    f16.fallback = &lv_font_montserrat_16;
    f20 = font_vn_20;
    f20.fallback = &lv_font_montserrat_20;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(kFurDayHex), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* Outer progress / countdown / mic pulse / hold-confirm ring inside safe diameter */
    int ring_d = kSafeR * 2;
    s_ring_arc = lv_arc_create(scr);
    lv_obj_set_size(s_ring_arc, ring_d, ring_d);
    lv_obj_center(s_ring_arc);
    lv_arc_set_rotation(s_ring_arc, 0);
    lv_arc_set_bg_angles(s_ring_arc, 0, 360);
    lv_arc_set_angles(s_ring_arc, 0, 0);
    lv_obj_remove_style(s_ring_arc, nullptr, LV_PART_KNOB);
    lv_obj_clear_flag(s_ring_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(s_ring_arc, 7, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring_arc, 7, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ring_arc, lv_color_hex(0xE8D8C6), LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring_arc, C_PEACH, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_ring_arc, true, LV_PART_INDICATOR);

    /* Subtle connectivity dot inside top safe rim */
    s_status_dot = lv_obj_create(scr);
    lv_obj_remove_style_all(s_status_dot);
    lv_obj_set_size(s_status_dot, 8, 8);
    lv_obj_set_style_radius(s_status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_status_dot, C_CORAL, 0);
    lv_obj_set_style_bg_opa(s_status_dot, LV_OPA_COVER, 0);
    lv_obj_align(s_status_dot, LV_ALIGN_CENTER, 0, -(kSafeR - 14));

    build_face_layer(scr);
    build_parent_view(scr);
    build_ota_view(scr);
    build_switch_confirm_modal(scr);
    /* Ring is a thin non-clickable band at the safe rim: keep it above the full-width bottom
     * segments / parent tabs so countdown, story progress and the 1.5 s hold ring stay visible. */
    lv_obj_move_foreground(s_ring_arc);

    /* Floating notice pill inside upper safe area */
    s_notice_pill = lv_obj_create(scr);
    lv_obj_set_style_radius(s_notice_pill, 14, 0);
    lv_obj_set_style_bg_color(s_notice_pill, C_CARD_SOFT, 0);
    lv_obj_set_style_bg_opa(s_notice_pill, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_notice_pill, 1, 0);
    lv_obj_set_style_border_color(s_notice_pill, C_PEACH, 0);
    lv_obj_set_style_pad_hor(s_notice_pill, 12, 0);
    lv_obj_set_style_pad_ver(s_notice_pill, 5, 0);
    lv_obj_set_size(s_notice_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(s_notice_pill, LV_ALIGN_CENTER, 0, -(kSafeR - 42));
    lv_obj_add_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);

    s_notice_lbl = lv_label_create(s_notice_pill);
    lv_label_set_text(s_notice_lbl, "");
    lv_obj_set_style_text_font(s_notice_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_notice_lbl, C_CREAM, 0);

    /* Apply saved/default hardware display + touch rotation before backlight turns on */
    device_config_t init_cfg;
    app_state_get_config(&init_cfg);
    if (bsp_display_set_rotation_deg(init_cfg.screen_rotation) == ESP_OK) {
        s_applied_rotation = init_cfg.screen_rotation;
    }

    /* Long press (= talk) after 0.65 s: forgiving for slow child taps */
    for (lv_indev_t *in = lv_indev_get_next(nullptr); in; in = lv_indev_get_next(in)) {
        if (lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER) lv_indev_set_long_press_time(in, kLongPressMs);
    }
    load_hint_count();

    apply_brightness(kBrightNormal);
    lv_timer_create(ui_tick_cb, 40, nullptr);          /* 25 FPS smooth face animation */
    lv_timer_create(gesture_hold_tick_cb, 30, nullptr); /* 33 Hz swipe & hold ring */
}
