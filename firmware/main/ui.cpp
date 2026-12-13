/* SPDX-License-Identifier: Apache-2.0
 * Round 360x360 LVGL 9 UI: Full-Screen Animated Pixel-Art Bé Thỏ Face (v0.6.1).
 * The LCD sits inside a 3D-printed bunny head (physical ears/body), so the screen IS the face:
 *   - 25 fps procedural face animation: random blinks, glances, touch-follow eyes, nose twitch,
 *     real-time PCM audio lip-flap, glowing blush cheeks, and per-state expressions.
 *   - All critical features stay inside CONFIG_STORY_PAL_FACE_SAFE_RADIUS (default 150 px = Ø300 px).
 *   - Horizontal swipe left opens the Parent UI (swipe right to return) with floating tab dock
 *     and configurable 1.5 s press-and-hold filling ring on sensitive parent actions.
 *   - v0.6.1 pastel kawaii big-touch design: keeps the whole-face story gesture model
 *     (tap = pause/resume, long press = talk, swipe L/R = next/prev, swipe U/D = volume) and
 *     large edge-reaching hit zones while rendering soft rounded pastel bean/pill buttons,
 *     pixel-art UI icons, small floating feedback bubbles near the mouth, and keeping the
 *     bunny's full smiling face visible across every screen. */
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
#include "power_mgr.h"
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
constexpr int kBrightBattery = 22;
constexpr int kBrightBatteryDim = 8;
constexpr int kBrightDimPlay = 14;
constexpr int kBrightCritical = 18;
constexpr int64_t kAutoDimAfterUs = 25LL * 1000000LL;
constexpr int kSwipeMinDx = 54;
constexpr int kSwipeSuppressDx = 28;
constexpr int64_t kSwipeSuppressUs = 380000LL;

/* Touch-target geometry (px, relative to screen centre). Visual buttons are soft pastel
 * pills/beans nestled cleanly inside kSafeR without clipping, wrapped in invisible
 * edge-reaching hit zones so 5-year-old taps still enjoy >=140 px targets with zero overlap. */
constexpr int kSplitHitTop = 26;           /* invisible left/right hit zones start here */
constexpr int kBottomHitTop = 34;          /* invisible single bottom hit zone starts here */
constexpr int kParentTabHitTop = 60;       /* parent floating dock hit zone top */
constexpr int kParentDockY = 86;           /* parent floating pill dock centre Y */
constexpr int kPausedFaceDy = -28;
constexpr int kSwitchFaceDy = -20;
constexpr int kTaskFaceDy = -24;
constexpr int kHintFaceDy = -16;
constexpr int kListenFaceDy = -8;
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
constexpr uint32_t kDarkParentHex = 0x2B2338; /* cozy warm twilight plum matching bunny outline */

/* Cohesive Pastel Bunny Palette (v0.6.1) */
struct PlushStyle {
    lv_color_t fill;
    lv_color_t border;
    lv_color_t shadow;
};

const lv_color_t C_BG_DARK = lv_color_hex(0x2B2338);
const lv_color_t C_CARD = lv_color_hex(0x3B314D);
const lv_color_t C_CARD_BORDER = lv_color_hex(0x56496E);
const lv_color_t C_CARD_SHADOW = lv_color_hex(0x1F192A);
const lv_color_t C_RING_TRACK_LIGHT = lv_color_hex(0xEEDFCF);
const lv_color_t C_RING_TRACK_DARK = lv_color_hex(0x3E3352);

const lv_color_t C_CLOUD = lv_color_hex(0xFFFDF9);
const lv_color_t C_CLOUD_BORDER = lv_color_hex(0xE8D2BC);
const lv_color_t C_CLOUD_SHADOW = lv_color_hex(0xDCC2A8);

const lv_color_t C_INK = lv_color_hex(0x4A3548);
const lv_color_t C_INK_DARK = lv_color_hex(0x30243A);
const lv_color_t C_INK_SOFT = lv_color_hex(0x8C6F7A);
const lv_color_t C_CREAM = lv_color_hex(0xFFF6E8);
const lv_color_t C_MUTED = lv_color_hex(0xC8B9DC);

const lv_color_t C_PEACH = lv_color_hex(0xF5BA86);
const lv_color_t C_ORANGE = lv_color_hex(0xD96B38);
const lv_color_t C_PINK = lv_color_hex(0xF5B4C9);
const lv_color_t C_MINT = lv_color_hex(0x7EDFB5);
const lv_color_t C_SKY = lv_color_hex(0x8CCCF0);
const lv_color_t C_LAVENDER = lv_color_hex(0xC6B7F5);
const lv_color_t C_CORAL = lv_color_hex(0xF3A8A8);
const lv_color_t C_CRIT_RED = lv_color_hex(0xC93A5C);
const lv_color_t C_GOLD = lv_color_hex(0xFFCC34);
const lv_color_t C_GOLD_INK = lv_color_hex(0xA67216);

const PlushStyle kStyleBlush  = {lv_color_hex(0xFFD6E3), lv_color_hex(0xF5B4C9), lv_color_hex(0xE096AE)};
const PlushStyle kStyleCarrot = {lv_color_hex(0xFFD8B3), lv_color_hex(0xF5BA86), lv_color_hex(0xDF9B63)};
const PlushStyle kStyleMint   = {lv_color_hex(0xC5F2DC), lv_color_hex(0x96E0BC), lv_color_hex(0x6FC49B)};
const PlushStyle kStyleSky    = {lv_color_hex(0xCDECFB), lv_color_hex(0x9CD5F3), lv_color_hex(0x78B9DC)};
const PlushStyle kStyleRose   = {lv_color_hex(0xFFD1D1), lv_color_hex(0xF3A8A8), lv_color_hex(0xDB8A8A)};
const PlushStyle kStyleLav    = {lv_color_hex(0xE2D9FD), lv_color_hex(0xC6B7F5), lv_color_hex(0xA694DF)};

lv_font_t f16;
lv_font_t f20;

enum UiIcon {
    UI_ICO_PLAY = 0,
    UI_ICO_PAUSE,
    UI_ICO_MIC,
    UI_ICO_NEXT,
    UI_ICO_PREV,
    UI_ICO_CHECK,
    UI_ICO_HOME,
    UI_ICO_VOL_HI,
    UI_ICO_VOL_LO,
    UI_ICO_VOL_MUTE,
    UI_ICO_ARROWS_LR,
    UI_ICO_ARROWS_UD,
    UI_ICO_MOON,
    UI_ICO_POWER,
    UI_ICO_COUNT,
};

enum BatIcon {
    BAT_ICO_FULL = 0,
    BAT_ICO_HIGH,
    BAT_ICO_MED,
    BAT_ICO_LOW,
    BAT_ICO_CRIT,
    BAT_ICO_CHG_1,
    BAT_ICO_CHG_2,
    BAT_ICO_CHG_3,
    BAT_ICO_CHG_4,
    BAT_ICO_USB,
    BAT_ICO_COUNT,
};

/* PSRAM-backed modular pixel-art face & UI icon bitmaps (~270 KB total PSRAM) */
lv_image_dsc_t s_eyes_dsc[FACE_EYE_COUNT];
lv_image_dsc_t s_mouths_dsc[FACE_MOUTH_COUNT];
lv_image_dsc_t s_nose_dsc;
lv_image_dsc_t s_blush_dsc;
lv_image_dsc_t s_whisker_dsc;
lv_image_dsc_t s_carrot_sm_dsc;  /* 24x24 wallet / cost icon */
lv_image_dsc_t s_carrot_lg_dsc;  /* 36x36 eating prop */
lv_image_dsc_t s_star_sm_dsc;    /* 24x24 wallet icon */
lv_image_dsc_t s_brush_dsc;
lv_image_dsc_t s_zzz_dsc;
lv_image_dsc_t s_sparkle_lg_dsc;
lv_image_dsc_t s_sparkle_sm_dsc;
lv_image_dsc_t s_ui_ico_dsc[UI_ICO_COUNT];
lv_image_dsc_t s_bat_ico_sm_dsc[BAT_ICO_COUNT]; /* 32x20 for idle badge & parent strip */
lv_image_dsc_t s_bat_ico_lg_dsc[BAT_ICO_COUNT]; /* 48x30 for parent Máy big battery card */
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
lv_obj_t *s_bat_pill = nullptr;      /* compact top battery pill on idle/home face */
lv_obj_t *s_bat_pill_ico = nullptr;
lv_obj_t *s_bat_pill_lbl = nullptr;
BatIcon s_last_bat_pill_ico = (BatIcon)-1;
char s_last_bat_pill_txt[16] = {};
lv_obj_t *s_chin_timer = nullptr;
lv_obj_t *s_chin_done_btn = nullptr;
lv_obj_t *s_chin_caption = nullptr;
lv_obj_t *s_listen_pill = nullptr;
lv_obj_t *s_face_dots = nullptr;

/* v0.6.1 pastel big-target child UI */
lv_obj_t *s_top_caption = nullptr;   /* short line above the eyes (NO_CARROTS) */
lv_obj_t *s_home_seg = nullptr;      /* NO_CARROTS: plush Về nhà pill + big bottom hit zone */
lv_obj_t *s_pause_layer = nullptr;   /* story paused: Nói | Đổi pastel beans + Chạm nghe cloud */
lv_obj_t *s_resume_pill = nullptr;
lv_obj_t *s_play_hint = nullptr;     /* translucent gesture cheat-sheet below mouth */
lv_obj_t *s_flash = nullptr;         /* small cute feedback bubble near mouth */
lv_obj_t *s_flash_ico = nullptr;     /* pixel-art icon image inside feedback bubble */
lv_obj_t *s_flash_lbl = nullptr;
int64_t s_flash_until_us = 0;
int64_t s_hint_until_us = 0;
int s_hint_shown = 0;
int64_t s_last_tap_us = 0;
int64_t s_switch_opened_us = 0;
bool s_touch_moved = false;
bool s_long_fired = false;

/* Story-Switch Confirm: two pastel plush beans (left = Đổi -1🥕, right = Nghe tiếp) */
lv_obj_t *s_switch_modal = nullptr;
lv_obj_t *s_switch_wallet_lbl = nullptr;

/* Power Screen overlay (swipe UP from home/idle): Ngủ | Tắt nguồn (1.5s hold) + Quay lại */
lv_obj_t *s_power_layer = nullptr;
lv_obj_t *s_power_hdr = nullptr;
lv_obj_t *s_power_sub = nullptr;
int64_t s_power_opened_us = 0;

/* OTA View widgets */
lv_obj_t *s_ota_pct_lbl = nullptr;
lv_obj_t *s_ota_ver_lbl = nullptr;

/* Parent Screen widgets (reached via swipe left) */
lv_obj_t *s_parent_hdr = nullptr;
lv_obj_t *s_parent_hold_hint = nullptr;
lv_obj_t *s_p_bat_strip = nullptr;
lv_obj_t *s_p_bat_strip_ico = nullptr;
lv_obj_t *s_p_bat_strip_lbl = nullptr;
lv_obj_t *s_p_bat_card = nullptr;
lv_obj_t *s_p_bat_card_ico = nullptr;
lv_obj_t *s_p_bat_card_main = nullptr;
lv_obj_t *s_p_bat_card_sub = nullptr;
lv_obj_t *s_ptab_missions = nullptr;
lv_obj_t *s_ptab_wallet = nullptr;
lv_obj_t *s_ptab_system = nullptr;
lv_obj_t *s_pbtn_tab_vis[3] = {};
lv_obj_t *s_pbtn_tab_lbl[3] = {};
int s_parent_active_tab = 0;
bool s_parent_pending_hdr = false;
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
    HOLD_POWER_OFF,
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

/* Additional LVGL dirty-check caches & dynamic timer handles for zero-QSPI idle */
lv_timer_t *s_ui_timer = nullptr;
lv_timer_t *s_gesture_timer = nullptr;
uint32_t s_cur_ui_period = 40;
uint32_t s_cur_gesture_period = 30;
uint32_t s_cur_indev_period = 33;
uint32_t s_cur_refr_period = 33;
uint32_t s_last_dot_u32 = 0xFFFFFFFFU;
uint32_t s_last_ring_track_u32 = 0xFFFFFFFFU;
int s_last_ring_ind_w = -1;
uint32_t s_last_bat_border_u32 = 0xFFFFFFFFU;
uint32_t s_last_bat_txt_u32 = 0xFFFFFFFFU;
int s_last_bat_opa = -1;
char s_last_chin_cap_txt[160] = {};
int s_last_chin_cap_y = 9999;
int s_last_chin_wallet_y = 9999;

uint32_t lv_tick_esp_timer_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

inline void set_obj_hidden(lv_obj_t *obj, bool hide)
{
    if (!obj) return;
    bool is_hidden = lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN);
    if (hide && !is_hidden) lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    else if (!hide && is_hidden) lv_obj_clear_flag(obj, LV_OBJ_FLAG_HIDDEN);
}

inline void set_status_dot_color_if(lv_color_t c)
{
    uint32_t u = lv_color_to_u32(c);
    if (u != s_last_dot_u32) {
        s_last_dot_u32 = u;
        lv_obj_set_style_bg_color(s_status_dot, c, 0);
    }
}

inline void set_ring_track_color_if(lv_color_t c)
{
    uint32_t u = lv_color_to_u32(c);
    if (u != s_last_ring_track_u32) {
        s_last_ring_track_u32 = u;
        lv_obj_set_style_arc_color(s_ring_arc, c, LV_PART_MAIN);
    }
}

inline void set_ring_ind_width_if(int w)
{
    if (w != s_last_ring_ind_w) {
        s_last_ring_ind_w = w;
        lv_obj_set_style_arc_width(s_ring_arc, w, LV_PART_INDICATOR);
    }
}

void update_ui_timer_pacing(bool fast, bool dimmed)
{
    uint32_t want_ui = fast ? 40 : (dimmed ? 1000 : 500);
    uint32_t want_gest = fast ? 30 : (dimmed ? 150 : 100);
    uint32_t want_indev = fast ? 33 : (dimmed ? 150 : 100);
    uint32_t want_refr = fast ? 33 : (dimmed ? 500 : 250);
    if (s_ui_timer && want_ui != s_cur_ui_period) {
        lv_timer_set_period(s_ui_timer, want_ui);
        s_cur_ui_period = want_ui;
    }
    if (s_gesture_timer && want_gest != s_cur_gesture_period) {
        lv_timer_set_period(s_gesture_timer, want_gest);
        s_cur_gesture_period = want_gest;
    }
    if (want_indev != s_cur_indev_period) {
        for (lv_indev_t *in = lv_indev_get_next(nullptr); in; in = lv_indev_get_next(in)) {
            if (lv_indev_get_type(in) == LV_INDEV_TYPE_POINTER) {
                lv_timer_t *rt = lv_indev_get_read_timer(in);
                if (rt) lv_timer_set_period(rt, want_indev);
            }
        }
        s_cur_indev_period = want_indev;
    }
    if (want_refr != s_cur_refr_period) {
        lv_display_t *disp = lv_display_get_default();
        if (disp) {
            lv_timer_t *rt = lv_display_get_refr_timer(disp);
            if (rt) lv_timer_set_period(rt, want_refr);
        }
        s_cur_refr_period = want_refr;
    }
}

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

    struct IconSrc { const uint8_t *src; int w; int h; };
    const IconSrc kIcons[UI_ICO_COUNT] = {
        {kFacePart_ICO_PLAY, FACE_PART_ICO_PLAY_W, FACE_PART_ICO_PLAY_H},
        {kFacePart_ICO_PAUSE, FACE_PART_ICO_PAUSE_W, FACE_PART_ICO_PAUSE_H},
        {kFacePart_ICO_MIC, FACE_PART_ICO_MIC_W, FACE_PART_ICO_MIC_H},
        {kFacePart_ICO_NEXT, FACE_PART_ICO_NEXT_W, FACE_PART_ICO_NEXT_H},
        {kFacePart_ICO_PREV, FACE_PART_ICO_PREV_W, FACE_PART_ICO_PREV_H},
        {kFacePart_ICO_CHECK, FACE_PART_ICO_CHECK_W, FACE_PART_ICO_CHECK_H},
        {kFacePart_ICO_HOME, FACE_PART_ICO_HOME_W, FACE_PART_ICO_HOME_H},
        {kFacePart_ICO_VOL_HI, FACE_PART_ICO_VOL_HI_W, FACE_PART_ICO_VOL_HI_H},
        {kFacePart_ICO_VOL_LO, FACE_PART_ICO_VOL_LO_W, FACE_PART_ICO_VOL_LO_H},
        {kFacePart_ICO_VOL_MUTE, FACE_PART_ICO_VOL_MUTE_W, FACE_PART_ICO_VOL_MUTE_H},
        {kFacePart_ICO_ARROWS_LR, FACE_PART_ICO_ARROWS_LR_W, FACE_PART_ICO_ARROWS_LR_H},
        {kFacePart_ICO_ARROWS_UD, FACE_PART_ICO_ARROWS_UD_W, FACE_PART_ICO_ARROWS_UD_H},
        {kFacePart_ICO_MOON, FACE_PART_ICO_MOON_W, FACE_PART_ICO_MOON_H},
        {kFacePart_ICO_POWER, FACE_PART_ICO_POWER_W, FACE_PART_ICO_POWER_H},
    };
    for (int i = 0; i < UI_ICO_COUNT; i++) {
        if (!expand_rect_bitmap(kIcons[i].src, kIcons[i].w, kIcons[i].h, 2, &s_ui_ico_dsc[i])) return;
        total += s_ui_ico_dsc[i].data_size;
    }

    const IconSrc kBatIcons[BAT_ICO_COUNT] = {
        {kFacePart_ICO_BAT_FULL, FACE_PART_ICO_BAT_FULL_W, FACE_PART_ICO_BAT_FULL_H},
        {kFacePart_ICO_BAT_HIGH, FACE_PART_ICO_BAT_HIGH_W, FACE_PART_ICO_BAT_HIGH_H},
        {kFacePart_ICO_BAT_MED, FACE_PART_ICO_BAT_MED_W, FACE_PART_ICO_BAT_MED_H},
        {kFacePart_ICO_BAT_LOW, FACE_PART_ICO_BAT_LOW_W, FACE_PART_ICO_BAT_LOW_H},
        {kFacePart_ICO_BAT_CRIT, FACE_PART_ICO_BAT_CRIT_W, FACE_PART_ICO_BAT_CRIT_H},
        {kFacePart_ICO_BAT_CHG_1, FACE_PART_ICO_BAT_CHG_1_W, FACE_PART_ICO_BAT_CHG_1_H},
        {kFacePart_ICO_BAT_CHG_2, FACE_PART_ICO_BAT_CHG_2_W, FACE_PART_ICO_BAT_CHG_2_H},
        {kFacePart_ICO_BAT_CHG_3, FACE_PART_ICO_BAT_CHG_3_W, FACE_PART_ICO_BAT_CHG_3_H},
        {kFacePart_ICO_BAT_CHG_4, FACE_PART_ICO_BAT_CHG_4_W, FACE_PART_ICO_BAT_CHG_4_H},
        {kFacePart_ICO_USB_PLUG, FACE_PART_ICO_USB_PLUG_W, FACE_PART_ICO_USB_PLUG_H},
    };
    for (int i = 0; i < BAT_ICO_COUNT; i++) {
        if (!expand_rect_bitmap(kBatIcons[i].src, kBatIcons[i].w, kBatIcons[i].h, 2, &s_bat_ico_sm_dsc[i])) return;
        if (!expand_rect_bitmap(kBatIcons[i].src, kBatIcons[i].w, kBatIcons[i].h, 3, &s_bat_ico_lg_dsc[i])) return;
        total += s_bat_ico_sm_dsc[i].data_size + s_bat_ico_lg_dsc[i].data_size;
    }

    total += s_nose_dsc.data_size + s_blush_dsc.data_size + s_whisker_dsc.data_size +
             s_carrot_sm_dsc.data_size + s_carrot_lg_dsc.data_size + s_star_sm_dsc.data_size +
             s_brush_dsc.data_size + s_zzz_dsc.data_size + s_sparkle_lg_dsc.data_size +
             s_sparkle_sm_dsc.data_size;
    s_assets_ready = true;
    ESP_LOGI(TAG, "Bunny Face + UI pixel assets ready in PSRAM (%u KB, safe_r=%d px, free PSRAM=%u KB)",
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
    battery_state_t bat;
    power_state_t pwr;
    app_state_get_battery(&bat);
    app_state_get_power(&pwr);
    bool crit = bat.valid && bat.present && !bat.usb_present && bat.level == BATTERY_LEVEL_CRITICAL;
    if (crit) apply_brightness(kBrightCritical);
    else if (pwr.on_battery) apply_brightness(kBrightBattery);
    else apply_brightness(kBrightNormal);
}

BatIcon select_battery_icon(const battery_state_t &bat, int anim_tick)
{
    if (!bat.present || bat.level == BATTERY_LEVEL_NO_BATTERY) {
        return BAT_ICO_USB;
    }
    if (bat.level == BATTERY_LEVEL_CHARGING) {
        int phase = (anim_tick / 14) % 4;
        return (BatIcon)(BAT_ICO_CHG_1 + phase);
    }
    if (bat.level == BATTERY_LEVEL_FULL || bat.charge_done) {
        return BAT_ICO_FULL;
    }
    if (bat.level == BATTERY_LEVEL_CRITICAL || bat.percent < 8) {
        return BAT_ICO_CRIT;
    }
    if (bat.level == BATTERY_LEVEL_LOW || bat.percent < 20) {
        return BAT_ICO_LOW;
    }
    if (bat.percent >= 80) return BAT_ICO_FULL;
    if (bat.percent >= 50) return BAT_ICO_HIGH;
    return BAT_ICO_MED;
}

lv_color_t battery_border_color(const battery_state_t &bat)
{
    if (!bat.present || bat.level == BATTERY_LEVEL_NO_BATTERY) return kStyleSky.border;
    switch (bat.level) {
    case BATTERY_LEVEL_CHARGING:
    case BATTERY_LEVEL_FULL:     return kStyleMint.border;
    case BATTERY_LEVEL_LOW:      return kStyleCarrot.border;
    case BATTERY_LEVEL_CRITICAL: return kStyleRose.border;
    default:                     return C_CLOUD_BORDER;
    }
}

void format_eta_vn(int mins, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    if (mins <= 0 || mins > 24 * 60) {
        out[0] = '\0';
        return;
    }
    int h = mins / 60;
    int m = mins % 60;
    if (h > 0 && m > 0) snprintf(out, cap, "~%dg%02dp", h, m);
    else if (h > 0) snprintf(out, cap, "~%dg", h);
    else snprintf(out, cap, "~%dp", m);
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

/* Soft plush pastel styling: rounded pill/bean, subtle 2 px border, crisp bottom tactile
 * shadow that squishes down smoothly on LV_STATE_PRESSED. */
void apply_plush_style(lv_obj_t *obj, const PlushStyle &st, int radius, int shadow_dy = 4)
{
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, st.fill, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 2, 0);
    lv_obj_set_style_border_color(obj, st.border, 0);
    lv_obj_set_style_border_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(obj, 4, 0);
    lv_obj_set_style_shadow_ofs_y(obj, shadow_dy, 0);
    lv_obj_set_style_shadow_spread(obj, 0, 0);
    lv_obj_set_style_shadow_color(obj, st.shadow, 0);
    lv_obj_set_style_shadow_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);

    lv_obj_set_style_bg_color(obj, lv_color_darken(st.fill, LV_OPA_10), LV_STATE_PRESSED);
    lv_obj_set_style_translate_y(obj, shadow_dy > 1 ? shadow_dy - 1 : 2, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_ofs_y(obj, 1, LV_STATE_PRESSED);
    lv_obj_set_style_shadow_width(obj, 2, LV_STATE_PRESSED);
}

lv_obj_t *create_plush_btn(lv_obj_t *parent, int w, int h, const PlushStyle &st, int radius,
                           int shadow_dy = 4, int ext_click = 6)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, h);
    apply_plush_style(btn, st, radius, shadow_dy);
    lv_obj_clear_flag(btn, LV_OBJ_FLAG_SCROLLABLE);
    if (ext_click > 0) lv_obj_set_ext_click_area(btn, ext_click);
    lv_obj_add_event_cb(btn, on_any_btn_pressed, LV_EVENT_PRESSED, nullptr);
    return btn;
}

lv_obj_t *create_plush_text_btn(lv_obj_t *parent, int w, int h, const PlushStyle &st, const char *text,
                                lv_color_t fg, lv_obj_t **lbl_out = nullptr, const lv_font_t *font = nullptr,
                                int radius = -1, int shadow_dy = 4, int ext_click = 6)
{
    lv_obj_t *btn = create_plush_btn(parent, w, h, st, radius >= 0 ? radius : h / 2, shadow_dy, ext_click);
    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font ? font : &f16, 0);
    lv_obj_set_style_text_color(lbl, fg, 0);
    lv_obj_center(lbl);
    if (lbl_out) *lbl_out = lbl;
    return btn;
}

/* Soft translucent milk-white cloud pill for hints, speech bubbles, and resume/listening pills. */
lv_obj_t *create_cloud_pill(lv_obj_t *parent, int w, int h, lv_color_t border_col, int radius = -1)
{
    lv_obj_t *pill = lv_obj_create(parent);
    lv_obj_remove_style_all(pill);
    if (w > 0) lv_obj_set_width(pill, w);
    else lv_obj_set_width(pill, LV_SIZE_CONTENT);
    lv_obj_set_height(pill, h);
    lv_obj_set_style_radius(pill, radius >= 0 ? radius : h / 2, 0);
    lv_obj_set_style_bg_color(pill, C_CLOUD, 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_90, 0);
    lv_obj_set_style_border_width(pill, 2, 0);
    lv_obj_set_style_border_color(pill, border_col, 0);
    lv_obj_set_style_border_opa(pill, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(pill, 4, 0);
    lv_obj_set_style_shadow_ofs_y(pill, 3, 0);
    lv_obj_set_style_shadow_color(pill, C_CLOUD_SHADOW, 0);
    lv_obj_set_style_shadow_opa(pill, LV_OPA_60, 0);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
    return pill;
}

/* Optically centered horizontal flex container for [pixel-art icon] + [1-2 word label]. */
lv_obj_t *make_centered_row(lv_obj_t *parent, int gap)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, gap, 0);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_center(row);
    return row;
}

lv_obj_t *add_ui_icon(lv_obj_t *parent, UiIcon ico)
{
    lv_obj_t *im = lv_image_create(parent);
    if (s_assets_ready && ico >= 0 && ico < UI_ICO_COUNT && s_ui_ico_dsc[ico].data) {
        lv_image_set_src(im, &s_ui_ico_dsc[ico]);
    }
    lv_obj_clear_flag(im, LV_OBJ_FLAG_CLICKABLE);
    return im;
}

lv_obj_t *add_row_label(lv_obj_t *parent, const char *text, const lv_font_t *font, lv_color_t fg)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, fg, 0);
    return lbl;
}

/* Fullscreen, transparent, NON-clickable container: taps that miss its children fall
 * through to whatever is underneath (e.g. the face). */
lv_obj_t *make_passthrough_layer(lv_obj_t *parent)
{
    lv_obj_t *c = make_fullscreen_layer(parent);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_CLICKABLE);
    return c;
}

/* Forward outer hit-zone pressed state to its inner visual plush pill so edge taps still
 * animate the squish + play the tick sound. */
void on_hit_zone_feedback(lv_event_t *e)
{
    auto *vis = (lv_obj_t *)lv_event_get_user_data(e);
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        wake_brightness();
        play_tick_sound();
        if (vis) lv_obj_add_state(vis, LV_STATE_PRESSED);
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (vis) lv_obj_clear_state(vis, LV_STATE_PRESSED);
    }
}

/* Invisible edge-reaching hit zone [zx0,zx1) x [zy0,zy1) containing a soft pastel visual pill
 * centred at (vcx, vcy) of size vw x vh (all coords screen-centre-relative). */
lv_obj_t *create_hit_zone_plush(lv_obj_t *parent, int zx0, int zy0, int zx1, int zy1,
                                int vcx, int vcy, int vw, int vh,
                                const PlushStyle &st, int radius, lv_obj_t **vis_out)
{
    lv_obj_t *zone = lv_obj_create(parent);
    lv_obj_remove_style_all(zone);
    lv_obj_set_pos(zone, kCenter + zx0, kCenter + zy0);
    lv_obj_set_size(zone, zx1 - zx0, zy1 - zy0);
    lv_obj_add_flag(zone, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(zone, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(zone, LV_OBJ_FLAG_OVERFLOW_VISIBLE);

    lv_obj_t *vis = lv_obj_create(zone);
    lv_obj_remove_style_all(vis);
    lv_obj_set_size(vis, vw, vh);
    lv_obj_set_pos(vis, (vcx - vw / 2) - zx0, (vcy - vh / 2) - zy0);
    apply_plush_style(vis, st, radius, 4);
    lv_obj_clear_flag(vis, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(vis, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_add_event_cb(zone, on_hit_zone_feedback, LV_EVENT_PRESSED, vis);
    lv_obj_add_event_cb(zone, on_hit_zone_feedback, LV_EVENT_RELEASED, vis);
    lv_obj_add_event_cb(zone, on_hit_zone_feedback, LV_EVENT_PRESS_LOST, vis);
    if (vis_out) *vis_out = vis;
    return zone;
}

/* Half-width of the visible (safe) circle at height y. */
int safe_half_width(int y)
{
    int r2 = kSafeR * kSafeR - y * y;
    return r2 > 0 ? (int)sqrtf((float)r2) : 0;
}

void show_flash(UiIcon ico, const char *text, lv_color_t border_col)
{
    if (!s_flash) return;
    if (s_assets_ready && ico >= 0 && ico < UI_ICO_COUNT && s_ui_ico_dsc[ico].data) {
        lv_image_set_src(s_flash_ico, &s_ui_ico_dsc[ico]);
    }
    lv_label_set_text(s_flash_lbl, text ? text : "");
    lv_obj_set_style_border_color(s_flash, border_col, 0);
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

lv_obj_t *build_page_dots(lv_obj_t *parent, int active_idx, bool light_bg, int y_ofs = -1)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, 32, 8);
    lv_obj_align(bar, LV_ALIGN_CENTER, 0, y_ofs >= 0 ? y_ofs : (kSafeR - 18));
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);

    lv_color_t active_c = light_bg ? C_ORANGE : C_PEACH;
    lv_color_t dim_c = light_bg ? lv_color_hex(0xC4AE9E) : C_MUTED;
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
    case HOLD_POWER_OFF:
        if (app_state_get_mode() == APP_MODE_POWER_MENU &&
            power_mgr_request_poweroff("manual", false)) {
            if (s_power_layer) lv_obj_add_flag(s_power_layer, LV_OBJ_FLAG_HIDDEN);
        }
        break;
    default: break;
    }
}

void update_parent_header(void)
{
    if (!s_parent_hdr) return;
    if (s_parent_active_tab == 0) {
        lv_label_set_text(s_parent_hdr, s_parent_pending_hdr ? "Phụ huynh • Duyệt" : "Phụ huynh • Việc");
    } else if (s_parent_active_tab == 1) {
        lv_label_set_text(s_parent_hdr, "Phụ huynh • Ví");
    } else {
        lv_label_set_text(s_parent_hdr, "Phụ huynh • Máy");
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
            lv_obj_set_style_bg_opa(s_pbtn_tab_vis[i], LV_OPA_COVER, 0);
            lv_obj_set_style_bg_color(s_pbtn_tab_vis[i], kStyleCarrot.fill, 0);
            lv_obj_set_style_text_color(s_pbtn_tab_lbl[i], C_INK_DARK, 0);
        } else {
            lv_obj_add_flag(tabs[i], LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_opa(s_pbtn_tab_vis[i], LV_OPA_TRANSP, 0);
            lv_obj_set_style_text_color(s_pbtn_tab_lbl[i], C_CREAM, 0);
        }
    }
    update_parent_header();
    if (s_p_bat_strip && s_parent_hold_hint) {
        if (tab == 2) {
            lv_obj_add_flag(s_p_bat_strip, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_parent_hold_hint, "Quẹt phải để về");
            lv_obj_set_style_text_color(s_parent_hold_hint, C_MUTED, 0);
            lv_obj_clear_flag(s_parent_hold_hint, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(s_p_bat_strip, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_parent_hold_hint, LV_OBJ_FLAG_HIDDEN);
        }
    }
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

void open_power_screen(void)
{
    cancel_parent_hold();
    s_power_opened_us = esp_timer_get_time();
    if (s_power_hdr) lv_label_set_text(s_power_hdr, "Nghỉ ngơi?");
    if (s_power_sub) {
        device_config_t cfg;
        app_state_get_config(&cfg);
        int hold_ms = cfg.parent_confirm_hold_ms > 0 ? cfg.parent_confirm_hold_ms : 1500;
        char sb[48];
        snprintf(sb, sizeof(sb), "Giữ %.1fs để tắt nguồn", (float)hold_ms / 1000.0f);
        lv_label_set_text(s_power_sub, sb);
        lv_obj_set_style_text_color(s_power_sub, C_INK_SOFT, 0);
    }
    app_state_set_mode(APP_MODE_POWER_MENU);
}

void close_power_screen(void)
{
    cancel_parent_hold();
    app_state_set_mode(APP_MODE_IDLE);
}

void on_power_sleep_click(lv_event_t *)
{
    if (esp_timer_get_time() - s_power_opened_us < 400000LL) return;
    if (app_state_get_mode() != APP_MODE_POWER_MENU) return;
    if (!accept_tap()) return;
    wake_brightness();
    if (power_mgr_request_sleep("manual")) {
        if (s_power_layer) lv_obj_add_flag(s_power_layer, LV_OBJ_FLAG_HIDDEN);
    }
}

void on_power_cancel_click(lv_event_t *)
{
    if (esp_timer_get_time() - s_power_opened_us < 300000LL) return;
    if (!accept_tap()) return;
    wake_brightness();
    close_power_screen();
}

void on_power_off_hold(lv_event_t *e)
{
    if (esp_timer_get_time() - s_power_opened_us < 400000LL) return;
    lv_event_code_t code = lv_event_get_code(e);
    device_config_t cfg;
    app_state_get_config(&cfg);
    int hold_ms = cfg.parent_confirm_hold_ms > 0 ? cfg.parent_confirm_hold_ms : 1500;

    if (code == LV_EVENT_PRESSED) {
        wake_brightness();
        s_hold_action = HOLD_POWER_OFF;
        s_hold_start_us = esp_timer_get_time();
        s_hold_fired = false;
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        if (s_hold_action == HOLD_POWER_OFF) {
            int64_t held_ms = (esp_timer_get_time() - s_hold_start_us) / 1000LL;
            bool fired = s_hold_fired;
            cancel_parent_hold();
            if (s_power_sub) {
                char sb[48];
                snprintf(sb, sizeof(sb), "Giữ %.1fs để tắt nguồn", (float)hold_ms / 1000.0f);
                lv_label_set_text(s_power_sub, sb);
                lv_obj_set_style_text_color(s_power_sub, C_INK_SOFT, 0);
            }
            if (!fired && !is_swipe_suppressed() && held_ms >= 30 && held_ms < hold_ms) {
                char msg[64];
                snprintf(msg, sizeof(msg), "Giữ %.1fs để tắt nguồn!", (float)hold_ms / 1000.0f);
                app_state_set_notice(msg, 1800);
            }
        }
    }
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
        if (switch_confirm_is_open()) return; /* only the two big beans act */
        if (!accept_tap()) return;
        if (was_dim) return;                  /* first tap on a dimmed screen only wakes it */
        audio_player_toggle_pause();
        bool paused = snap_play_paused();
        show_flash(paused ? UI_ICO_PAUSE : UI_ICO_PLAY,
                   paused ? "Dừng" : "Nghe tiếp",
                   paused ? kStyleCarrot.border : kStyleMint.border);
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
    show_flash(UI_ICO_MIC, "Bé nói đi!", kStyleBlush.border);
    voice_vad_trigger();
}

void request_story_switch(bool prev)
{
    bool has_prev = prev && voice_vad_has_prev_story();
    show_flash(prev ? UI_ICO_PREV : UI_ICO_NEXT,
               has_prev ? "Truyện trước" : "Truyện khác",
               kStyleCarrot.border);
    if (prev) mission_mgr_request_prev_story();
    else mission_mgr_request_next_story();
}

void adjust_volume_with_flash(int delta)
{
    audio_player_adjust_volume(delta);
    int v = app_state_get_volume();
    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", v);
    UiIcon ico = v >= 50 ? UI_ICO_VOL_HI : (v > 0 ? UI_ICO_VOL_LO : UI_ICO_VOL_MUTE);
    show_flash(ico, buf, kStyleSky.border);
}

/* Stop the paused story cleanly and return to the home/idle face (no carrot spent;
 * clears audio_player active state so idle sleep and auto-OTA can run). */
void exit_story_to_idle(void)
{
    audio_player_stop_async();
    app_state_set_switch_confirm(false);
    app_state_set_play_info("", "", false, 0);
    app_state_set_mode(APP_MODE_IDLE);
    s_hint_until_us = 0;
    show_flash(UI_ICO_HOME, "Về nhà", kStyleCarrot.border);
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

    /* Compact top battery pill inside safe radius on idle/home face */
    s_bat_pill = create_cloud_pill(s_face_layer, 0, 26, C_CLOUD_BORDER, 13);
    lv_obj_set_style_pad_hor(s_bat_pill, 9, 0);
    lv_obj_set_style_pad_ver(s_bat_pill, 0, 0);
    lv_obj_set_flex_flow(s_bat_pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_bat_pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_bat_pill, 5, 0);
    lv_obj_align(s_bat_pill, LV_ALIGN_CENTER, 0, -(kSafeR - 36));
    lv_obj_add_flag(s_bat_pill, LV_OBJ_FLAG_HIDDEN);

    s_bat_pill_ico = lv_image_create(s_bat_pill);
    if (s_assets_ready) lv_image_set_src(s_bat_pill_ico, &s_bat_ico_sm_dsc[BAT_ICO_FULL]);
    lv_obj_clear_flag(s_bat_pill_ico, LV_OBJ_FLAG_CLICKABLE);
    s_bat_pill_lbl = add_row_label(s_bat_pill, "--%", &f16, C_INK);

    /* Minimal Chin Wallet Pill (carrot + star) matching the soft cloud pill style */
    s_chin_wallet = create_cloud_pill(s_face_layer, 134, 30, C_CLOUD_BORDER, 15);
    lv_obj_align(s_chin_wallet, LV_ALIGN_CENTER, 0, 100);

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
    lv_obj_align(s_chin_timer, LV_ALIGN_CENTER, 0, -(kSafeR - 46));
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

    /* Floating listening cloud pill: [mic] Bé nói đi! */
    s_listen_pill = create_cloud_pill(s_face_layer, 164, 44, kStyleMint.border, 22);
    lv_obj_align(s_listen_pill, LV_ALIGN_CENTER, 0, 88);
    lv_obj_add_flag(s_listen_pill, LV_OBJ_FLAG_HIDDEN);
    {
        lv_obj_t *row = make_centered_row(s_listen_pill, 7);
        add_ui_icon(row, UI_ICO_MIC);
        add_row_label(row, "Bé nói đi!", &f16, C_INK);
    }

    /* One short, clear line above the eyes (NO_CARROTS) */
    s_top_caption = lv_label_create(s_face_layer);
    lv_label_set_text(s_top_caption, "");
    lv_obj_set_width(s_top_caption, 2 * safe_half_width(kSafeR - 36) - 8);
    lv_label_set_long_mode(s_top_caption, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_top_caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_top_caption, &f20, 0);
    lv_obj_set_style_text_color(s_top_caption, C_INK, 0);
    lv_obj_align(s_top_caption, LV_ALIGN_CENTER, 0, -(kSafeR - 46));
    lv_obj_add_flag(s_top_caption, LV_OBJ_FLAG_HIDDEN);

    /* Single big plush pastel pills (196x62 visible >=140 px) wrapped in invisible
     * full-width bottom hit zones (~291x116 px visible touch target): "Xong rồi!" & "Về nhà". */
    {
        lv_obj_t *done_vis = nullptr;
        s_chin_done_btn = create_hit_zone_plush(
            s_face_layer, -kCenter, kBottomHitTop, kCenter, kCenter,
            0, 74, 196, 62, kStyleMint, 31, &done_vis);
        lv_obj_t *row = make_centered_row(done_vis, 8);
        add_ui_icon(row, UI_ICO_CHECK);
        add_row_label(row, "Xong rồi!", &f20, C_INK_DARK);
        lv_obj_add_event_cb(s_chin_done_btn, on_task_done_clicked, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_flag(s_chin_done_btn, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t *home_vis = nullptr;
        s_home_seg = create_hit_zone_plush(
            s_face_layer, -kCenter, kBottomHitTop, kCenter, kCenter,
            0, 74, 196, 62, kStyleCarrot, 31, &home_vis);
        lv_obj_t *hrow = make_centered_row(home_vis, 8);
        add_ui_icon(hrow, UI_ICO_HOME);
        add_row_label(hrow, "Về nhà", &f20, C_INK_DARK);
        lv_obj_add_event_cb(s_home_seg, on_home_clicked, LV_EVENT_CLICKED, nullptr);
        lv_obj_add_flag(s_home_seg, LV_OBJ_FLAG_HIDDEN);
    }

    /* Story paused: full smiling face visible; tap upper face = resume; two soft pastel bean
     * buttons below (Nói | Đổi) wrapped in edge-reaching ~145x124 px hit zones; swipe down = home. */
    s_pause_layer = make_passthrough_layer(s_face_layer);
    lv_obj_add_flag(s_pause_layer, LV_OBJ_FLAG_HIDDEN);
    {
        lv_obj_t *talk_vis = nullptr;
        lv_obj_t *b_talk = create_hit_zone_plush(
            s_pause_layer, -kCenter, kSplitHitTop, -2, kCenter,
            -61, 62, 112, 64, kStyleBlush, 28, &talk_vis);
        lv_obj_t *ti = add_ui_icon(talk_vis, UI_ICO_MIC);
        lv_obj_align(ti, LV_ALIGN_CENTER, 0, -12);
        lv_obj_t *tl = add_row_label(talk_vis, "Nói", &f20, C_INK_DARK);
        lv_obj_align(tl, LV_ALIGN_CENTER, 0, 14);
        lv_obj_add_event_cb(b_talk, on_paused_talk, LV_EVENT_CLICKED, nullptr);

        lv_obj_t *next_vis = nullptr;
        lv_obj_t *b_next = create_hit_zone_plush(
            s_pause_layer, 2, kSplitHitTop, kCenter, kCenter,
            61, 62, 112, 64, kStyleCarrot, 28, &next_vis);
        lv_obj_t *ni = add_ui_icon(next_vis, UI_ICO_NEXT);
        lv_obj_align(ni, LV_ALIGN_CENTER, 0, -12);
        lv_obj_t *nl = add_row_label(next_vis, "Đổi", &f20, C_INK_DARK);
        lv_obj_align(nl, LV_ALIGN_CENTER, 0, 14);
        lv_obj_add_event_cb(b_next, on_paused_next, LV_EVENT_CLICKED, nullptr);

        lv_obj_t *exit_hint = add_row_label(s_pause_layer, "Quẹt xuống để về", &f16, C_INK_SOFT);
        lv_obj_clear_flag(exit_hint, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(exit_hint, LV_ALIGN_CENTER, 0, 114);

        s_resume_pill = create_cloud_pill(s_pause_layer, 148, 34, kStyleMint.border, 17);
        lv_obj_align(s_resume_pill, LV_ALIGN_CENTER, 0, -(kSafeR - 42));
        lv_obj_t *rrow = make_centered_row(s_resume_pill, 5);
        add_ui_icon(rrow, UI_ICO_PLAY);
        add_row_label(rrow, "Chạm nghe", &f16, C_INK);
    }

    /* Translucent gesture cheat-sheet for the first few stories (below mouth, pixel icons + 1 word) */
    s_play_hint = create_cloud_pill(s_face_layer, 204, 62, C_CLOUD_BORDER, 26);
    lv_obj_align(s_play_hint, LV_ALIGN_CENTER, 0, 79);
    lv_obj_add_flag(s_play_hint, LV_OBJ_FLAG_HIDDEN);
    {
        struct HintItem { UiIcon ico; const char *txt; int ix; int iy; };
        const HintItem kItems[4] = {
            {UI_ICO_PAUSE,     "Dừng", -68, -14},
            {UI_ICO_MIC,       "Nói",   20, -14},
            {UI_ICO_ARROWS_LR, "Đổi",  -68,  14},
            {UI_ICO_ARROWS_UD, "Loa",   20,  14},
        };
        for (int i = 0; i < 4; i++) {
            lv_obj_t *im = add_ui_icon(s_play_hint, kItems[i].ico);
            lv_obj_align(im, LV_ALIGN_CENTER, kItems[i].ix, kItems[i].iy);
            lv_obj_t *l = add_row_label(s_play_hint, kItems[i].txt, &f16, C_INK);
            lv_obj_align(l, LV_ALIGN_LEFT_MID, 102 + kItems[i].ix + 18, kItems[i].iy);
        }
    }

    /* Discoverable 2-page indicator dots */
    s_face_dots = build_page_dots(s_face_layer, 0, true);

    /* Small cute floating feedback bubble near the mouth/chin (never hides eyes or nose) */
    s_flash = create_cloud_pill(s_face_layer, 0, 44, kStyleCarrot.border, 22);
    lv_obj_set_style_min_width(s_flash, 124, 0);
    lv_obj_set_style_pad_hor(s_flash, 16, 0);
    lv_obj_set_flex_flow(s_flash, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_flash, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_flash, 7, 0);
    lv_obj_align(s_flash, LV_ALIGN_CENTER, 0, 87);
    lv_obj_add_flag(s_flash, LV_OBJ_FLAG_HIDDEN);
    s_flash_ico = add_ui_icon(s_flash, UI_ICO_PAUSE);
    s_flash_lbl = add_row_label(s_flash, "Dừng", &f16, C_INK);
}

void build_switch_confirm_modal(lv_obj_t *scr)
{
    /* Fullscreen tap-absorber: while open, ONLY the two pastel bean buttons act (no accidental
     * pause). The bunny's full smiling face stays visible between the header and the beans. */
    s_switch_modal = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_switch_modal, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *msg = lv_label_create(s_switch_modal);
    lv_label_set_text(msg, "Đổi truyện?");
    lv_obj_set_style_text_font(msg, &f20, 0);
    lv_obj_set_style_text_color(msg, C_INK, 0);
    lv_obj_align(msg, LV_ALIGN_CENTER, 0, -(kSafeR - 36));

    /* Centered [carrot] Còn N subtitle */
    lv_obj_t *wrow = make_centered_row(s_switch_modal, 5);
    lv_obj_align(wrow, LV_ALIGN_CENTER, 0, -(kSafeR - 60));
    lv_obj_t *wico = lv_image_create(wrow);
    if (s_assets_ready) lv_image_set_src(wico, &s_carrot_sm_dsc);
    lv_obj_clear_flag(wico, LV_OBJ_FLAG_CLICKABLE);
    s_switch_wallet_lbl = add_row_label(wrow, "Còn 5", &f16, C_ORANGE);

    /* Left: Carrot Apricot bean (Đổi -1 carrot), hit zone 145x124 px */
    lv_obj_t *yes_vis = nullptr;
    lv_obj_t *btn_yes = create_hit_zone_plush(
        s_switch_modal, -kCenter, kSplitHitTop, -2, kCenter,
        -61, 68, 112, 64, kStyleCarrot, 28, &yes_vis);
    {
        lv_obj_t *top_row = make_centered_row(yes_vis, 3);
        lv_obj_align(top_row, LV_ALIGN_CENTER, 0, -13);
        add_ui_icon(top_row, UI_ICO_NEXT);
        add_row_label(top_row, "-1", &f16, C_ORANGE);
        lv_obj_t *ci = lv_image_create(top_row);
        if (s_assets_ready) lv_image_set_src(ci, &s_carrot_sm_dsc);
        lv_obj_clear_flag(ci, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *yl = add_row_label(yes_vis, "Đổi", &f20, C_INK_DARK);
        lv_obj_align(yl, LV_ALIGN_CENTER, 0, 14);
    }
    lv_obj_add_event_cb(btn_yes, on_switch_yes, LV_EVENT_CLICKED, nullptr);

    /* Right: Fresh Mint bean (Nghe tiếp), hit zone 145x124 px */
    lv_obj_t *no_vis = nullptr;
    lv_obj_t *btn_no = create_hit_zone_plush(
        s_switch_modal, 2, kSplitHitTop, kCenter, kCenter,
        61, 68, 112, 64, kStyleMint, 28, &no_vis);
    {
        lv_obj_t *pi = add_ui_icon(no_vis, UI_ICO_PLAY);
        lv_obj_align(pi, LV_ALIGN_CENTER, 0, -13);
        lv_obj_t *nl = add_row_label(no_vis, "Nghe tiếp", &f16, C_INK_DARK);
        lv_obj_align(nl, LV_ALIGN_CENTER, 0, 14);
    }
    lv_obj_add_event_cb(btn_no, on_switch_no, LV_EVENT_CLICKED, nullptr);
}

void build_power_layer(lv_obj_t *scr)
{
    /* Swipe-UP Power Menu overlay on top of the yawning bunny face.
     * Two large pastel beans (Ngủ | Tắt nguồn with 1.5 s hold ring) + bottom Quay lại pill. */
    s_power_layer = make_passthrough_layer(scr);
    lv_obj_add_flag(s_power_layer, LV_OBJ_FLAG_HIDDEN);

    s_power_hdr = lv_label_create(s_power_layer);
    lv_label_set_text(s_power_hdr, "Nghỉ ngơi?");
    lv_obj_set_style_text_font(s_power_hdr, &f20, 0);
    lv_obj_set_style_text_color(s_power_hdr, C_INK, 0);
    lv_obj_align(s_power_hdr, LV_ALIGN_CENTER, 0, -(kSafeR - 36));
    lv_obj_clear_flag(s_power_hdr, LV_OBJ_FLAG_CLICKABLE);

    s_power_sub = lv_label_create(s_power_layer);
    lv_label_set_text(s_power_sub, "Giữ 1.5s để tắt nguồn");
    lv_obj_set_style_text_font(s_power_sub, &f16, 0);
    lv_obj_set_style_text_color(s_power_sub, C_INK_SOFT, 0);
    lv_obj_align(s_power_sub, LV_ALIGN_CENTER, 0, -(kSafeR - 58));
    lv_obj_clear_flag(s_power_sub, LV_OBJ_FLAG_CLICKABLE);

    /* Left: Lavender plush bean = Ngủ (Light Sleep, short tap) */
    lv_obj_t *sleep_vis = nullptr;
    lv_obj_t *btn_sleep = create_hit_zone_plush(
        s_power_layer, -kCenter, kSplitHitTop, -2, 98,
        -61, 60, 112, 64, kStyleLav, 28, &sleep_vis);
    {
        lv_obj_t *mi = add_ui_icon(sleep_vis, UI_ICO_MOON);
        lv_obj_align(mi, LV_ALIGN_CENTER, 0, -13);
        lv_obj_t *ml = add_row_label(sleep_vis, "Ngủ", &f20, C_INK_DARK);
        lv_obj_align(ml, LV_ALIGN_CENTER, 0, 14);
    }
    lv_obj_add_event_cb(btn_sleep, on_power_sleep_click, LV_EVENT_CLICKED, nullptr);

    /* Right: Rose plush bean = Tắt nguồn (Deepest Sleep, 1.5 s hold ring confirm) */
    lv_obj_t *off_vis = nullptr;
    lv_obj_t *btn_off = create_hit_zone_plush(
        s_power_layer, 2, kSplitHitTop, kCenter, 98,
        61, 60, 112, 64, kStyleRose, 28, &off_vis);
    {
        lv_obj_t *pi = add_ui_icon(off_vis, UI_ICO_POWER);
        lv_obj_align(pi, LV_ALIGN_CENTER, 0, -13);
        lv_obj_t *pl = add_row_label(off_vis, "Tắt nguồn", &f16, C_INK_DARK);
        lv_obj_align(pl, LV_ALIGN_CENTER, 0, 14);
    }
    lv_obj_add_event_cb(btn_off, on_power_off_hold, LV_EVENT_ALL, nullptr);

    /* Bottom clickable Quay lại pill + swipe-down hint */
    lv_obj_t *btn_back = create_cloud_pill(s_power_layer, 118, 30, C_CLOUD_BORDER, 15);
    lv_obj_add_flag(btn_back, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(btn_back, 14);
    lv_obj_align(btn_back, LV_ALIGN_CENTER, 0, 116);
    lv_obj_t *bl = add_row_label(btn_back, "Quay lại", &f16, C_INK);
    lv_obj_center(bl);
    lv_obj_add_event_cb(btn_back, on_any_btn_pressed, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(btn_back, on_power_cancel_click, LV_EVENT_CLICKED, nullptr);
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
    /* Cozy Twilight Plum Parent UI inside safe circle (harmonizes with bunny's plum outlines
     * and pastel buttons). Floating pill tab dock sits cleanly inside kSafeR with zero clipping,
     * backed by invisible edge-reaching hit zones for effortless thumb taps. */
    s_view_parent = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_parent, LV_OBJ_FLAG_HIDDEN);

    s_parent_hdr = lv_label_create(s_view_parent);
    lv_label_set_text(s_parent_hdr, "Phụ huynh • Việc");
    lv_obj_set_style_text_font(s_parent_hdr, &f16, 0);
    lv_obj_set_style_text_color(s_parent_hdr, kStyleCarrot.fill, 0);
    lv_obj_align(s_parent_hdr, LV_ALIGN_CENTER, 0, -(kSafeR - 36));

    /* Compact battery status strip right under header (visible across Việc/Ví tabs; swaps with hold hint) */
    s_p_bat_strip = lv_obj_create(s_view_parent);
    lv_obj_remove_style_all(s_p_bat_strip);
    lv_obj_set_size(s_p_bat_strip, LV_SIZE_CONTENT, 28);
    lv_obj_set_style_max_width(s_p_bat_strip, 196, 0);
    lv_obj_set_style_radius(s_p_bat_strip, 14, 0);
    lv_obj_set_style_bg_color(s_p_bat_strip, C_CARD, 0);
    lv_obj_set_style_bg_opa(s_p_bat_strip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_p_bat_strip, 1, 0);
    lv_obj_set_style_border_color(s_p_bat_strip, C_CARD_BORDER, 0);
    lv_obj_set_style_pad_hor(s_p_bat_strip, 9, 0);
    lv_obj_set_flex_flow(s_p_bat_strip, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(s_p_bat_strip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(s_p_bat_strip, 5, 0);
    lv_obj_align(s_p_bat_strip, LV_ALIGN_CENTER, 0, -(kSafeR - 66));
    lv_obj_clear_flag(s_p_bat_strip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_p_bat_strip, LV_OBJ_FLAG_SCROLLABLE);

    s_p_bat_strip_ico = lv_image_create(s_p_bat_strip);
    if (s_assets_ready) lv_image_set_src(s_p_bat_strip_ico, &s_bat_ico_sm_dsc[BAT_ICO_USB]);
    lv_obj_clear_flag(s_p_bat_strip_ico, LV_OBJ_FLAG_CLICKABLE);
    s_p_bat_strip_lbl = add_row_label(s_p_bat_strip, "Pin: đang đọc...", &f16, C_CREAM);

    s_parent_hold_hint = lv_label_create(s_view_parent);
    lv_label_set_text(s_parent_hold_hint, "Quẹt phải để về");
    lv_obj_set_width(s_parent_hold_hint, 2 * safe_half_width(kSafeR - 64) - 24);
    lv_label_set_long_mode(s_parent_hold_hint, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_parent_hold_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_parent_hold_hint, &f16, 0);
    lv_obj_set_style_text_color(s_parent_hold_hint, C_MUTED, 0);
    lv_obj_align(s_parent_hold_hint, LV_ALIGN_CENTER, 0, -(kSafeR - 64));
    lv_obj_add_flag(s_parent_hold_hint, LV_OBJ_FLAG_HIDDEN);

    auto make_tab_body = [&](lv_obj_t *parent) { return make_passthrough_layer(parent); };
    const int bw = 114, bh = 56, bx = 62;

    /* Tab 0: Missions / Approval */
    s_ptab_missions = make_tab_body(s_view_parent);

    s_p_approve_box = make_passthrough_layer(s_ptab_missions);
    lv_obj_add_flag(s_p_approve_box, LV_OBJ_FLAG_HIDDEN);

    s_p_approve_lbl = lv_label_create(s_p_approve_box);
    lv_label_set_text(s_p_approve_lbl, "Đánh răng");
    lv_obj_set_width(s_p_approve_lbl, 224);
    lv_label_set_long_mode(s_p_approve_lbl, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_p_approve_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_p_approve_lbl, &f20, 0);
    lv_obj_set_style_text_color(s_p_approve_lbl, C_CREAM, 0);
    lv_obj_align(s_p_approve_lbl, LV_ALIGN_CENTER, 0, -56);

    lv_obj_t *btn_good = create_plush_btn(s_p_approve_box, bw, bh, kStyleMint, 24, 4, 5);
    lv_obj_align(btn_good, LV_ALIGN_CENTER, -bx, -8);
    {
        lv_obj_t *grow = make_centered_row(btn_good, 5);
        add_ui_icon(grow, UI_ICO_CHECK);
        s_p_approve_good_lbl = add_row_label(grow, "Tốt +1", &f16, C_INK_DARK);
    }
    lv_obj_add_event_cb(btn_good, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_APPROVE_GOOD);

    lv_obj_t *btn_bad = create_plush_text_btn(s_p_approve_box, bw, bh, kStyleRose, "Chưa tốt",
                                              C_INK_DARK, nullptr, &f16, 24, 4, 5);
    lv_obj_align(btn_bad, LV_ALIGN_CENTER, bx, -8);
    lv_obj_add_event_cb(btn_bad, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_APPROVE_BAD);

    lv_obj_t *btn_skip = lv_button_create(s_p_approve_box);
    lv_obj_set_size(btn_skip, 116, 30);
    lv_obj_set_style_radius(btn_skip, 15, 0);
    lv_obj_set_style_bg_color(btn_skip, C_CARD, 0);
    lv_obj_set_style_bg_opa(btn_skip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn_skip, 1, 0);
    lv_obj_set_style_border_color(btn_skip, C_CARD_BORDER, 0);
    lv_obj_set_style_shadow_width(btn_skip, 0, 0);
    lv_obj_set_style_bg_color(btn_skip, lv_color_darken(C_CARD, LV_OPA_20), LV_STATE_PRESSED);
    lv_obj_set_style_translate_y(btn_skip, 2, LV_STATE_PRESSED);
    lv_obj_set_ext_click_area(btn_skip, 10);
    lv_obj_align(btn_skip, LV_ALIGN_CENTER, 0, 43);
    lv_obj_add_event_cb(btn_skip, on_any_btn_pressed, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(btn_skip, on_parent_approve_cancel, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *skip_lbl = add_row_label(btn_skip, "Bỏ qua", &f16, C_CREAM);
    lv_obj_center(skip_lbl);

    s_p_active_box = make_passthrough_layer(s_ptab_missions);
    lv_obj_add_flag(s_p_active_box, LV_OBJ_FLAG_HIDDEN);

    s_p_active_lbl = lv_label_create(s_p_active_box);
    lv_label_set_text(s_p_active_lbl, "");
    lv_obj_set_width(s_p_active_lbl, 224);
    lv_obj_set_style_text_align(s_p_active_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_p_active_lbl, &f20, 0);
    lv_obj_set_style_text_color(s_p_active_lbl, C_CREAM, 0);
    lv_obj_align(s_p_active_lbl, LV_ALIGN_CENTER, 0, -44);

    lv_obj_t *btn_af = create_plush_text_btn(s_p_active_box, bw, bh, kStyleMint, "Xong sớm",
                                             C_INK_DARK, nullptr, &f16, 24, 4, 5);
    lv_obj_align(btn_af, LV_ALIGN_CENTER, -bx, 18);
    lv_obj_add_event_cb(btn_af, on_parent_finish_active, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_ac = create_plush_text_btn(s_p_active_box, bw, bh, kStyleRose, "Hủy",
                                             C_INK_DARK, nullptr, &f16, 24, 4, 5);
    lv_obj_align(btn_ac, LV_ALIGN_CENTER, bx, 18);
    lv_obj_add_event_cb(btn_ac, on_parent_cancel_active, LV_EVENT_CLICKED, nullptr);

    s_p_launch_box = make_passthrough_layer(s_ptab_missions);

    const int gx[4] = {-61, 61, -61, 61};
    const int gy[4] = {-34, -34, 26, 26};
    const PlushStyle *gs[4] = {&kStyleCarrot, &kStyleSky, &kStyleMint, &kStyleLav};
    for (int i = 0; i < MAX_MISSION_TASKS; i++) {
        s_p_launch_btns[i] = create_plush_text_btn(s_p_launch_box, 114, 50, *gs[i], "",
                                                   C_INK_DARK, &s_p_launch_lbls[i], &f16, 20, 3, 4);
        lv_obj_set_width(s_p_launch_lbls[i], 104);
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
    lv_obj_set_width(s_p_wallet_info, 224);
    lv_obj_set_style_text_align(s_p_wallet_info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_p_wallet_info, &f16, 0);
    lv_obj_set_style_text_color(s_p_wallet_info, C_CREAM, 0);
    lv_obj_align(s_p_wallet_info, LV_ALIGN_CENTER, 0, -44);

    lv_obj_t *btn_wp = create_plush_btn(s_ptab_wallet, bw, bh, kStyleMint, 24, 4, 5);
    lv_obj_align(btn_wp, LV_ALIGN_CENTER, -bx, 18);
    {
        lv_obj_t *row = make_centered_row(btn_wp, 5);
        add_row_label(row, "+1", &f20, C_INK_DARK);
        lv_obj_t *ci = lv_image_create(row);
        if (s_assets_ready) lv_image_set_src(ci, &s_carrot_sm_dsc);
        lv_obj_clear_flag(ci, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_add_event_cb(btn_wp, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_WALLET_PLUS);

    lv_obj_t *btn_wm = create_plush_btn(s_ptab_wallet, bw, bh, kStyleRose, 24, 4, 5);
    lv_obj_align(btn_wm, LV_ALIGN_CENTER, bx, 18);
    {
        lv_obj_t *row = make_centered_row(btn_wm, 5);
        add_row_label(row, "-1", &f20, C_INK_DARK);
        lv_obj_t *ci = lv_image_create(row);
        if (s_assets_ready) lv_image_set_src(ci, &s_carrot_sm_dsc);
        lv_obj_clear_flag(ci, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_add_event_cb(btn_wm, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_WALLET_MINUS);

    /* Tab 2: System, Big Battery Card & OTA */
    s_ptab_system = make_tab_body(s_view_parent);
    lv_obj_add_flag(s_ptab_system, LV_OBJ_FLAG_HIDDEN);

    s_p_bat_card = lv_obj_create(s_ptab_system);
    lv_obj_remove_style_all(s_p_bat_card);
    lv_obj_set_size(s_p_bat_card, 236, 54);
    lv_obj_align(s_p_bat_card, LV_ALIGN_CENTER, 0, -40);
    lv_obj_set_style_radius(s_p_bat_card, 18, 0);
    lv_obj_set_style_bg_color(s_p_bat_card, C_CARD, 0);
    lv_obj_set_style_bg_opa(s_p_bat_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_p_bat_card, 2, 0);
    lv_obj_set_style_border_color(s_p_bat_card, C_CARD_BORDER, 0);
    lv_obj_set_style_pad_hor(s_p_bat_card, 10, 0);
    lv_obj_clear_flag(s_p_bat_card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s_p_bat_card, LV_OBJ_FLAG_SCROLLABLE);

    s_p_bat_card_ico = lv_image_create(s_p_bat_card);
    if (s_assets_ready) lv_image_set_src(s_p_bat_card_ico, &s_bat_ico_lg_dsc[BAT_ICO_USB]);
    lv_obj_align(s_p_bat_card_ico, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_clear_flag(s_p_bat_card_ico, LV_OBJ_FLAG_CLICKABLE);

    s_p_bat_card_main = lv_label_create(s_p_bat_card);
    lv_label_set_text(s_p_bat_card_main, "Pin: đang đọc...");
    lv_obj_set_width(s_p_bat_card_main, 160);
    lv_label_set_long_mode(s_p_bat_card_main, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_font(s_p_bat_card_main, &f16, 0);
    lv_obj_set_style_text_color(s_p_bat_card_main, C_CREAM, 0);
    lv_obj_align(s_p_bat_card_main, LV_ALIGN_LEFT_MID, 54, -10);

    s_p_bat_card_sub = lv_label_create(s_p_bat_card);
    lv_label_set_text(s_p_bat_card_sub, "—");
    lv_obj_set_width(s_p_bat_card_sub, 160);
    lv_label_set_long_mode(s_p_bat_card_sub, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_font(s_p_bat_card_sub, &f16, 0);
    lv_obj_set_style_text_color(s_p_bat_card_sub, C_MUTED, 0);
    lv_obj_align(s_p_bat_card_sub, LV_ALIGN_LEFT_MID, 54, 11);

    s_parent_info = lv_label_create(s_ptab_system);
    lv_label_set_text(s_parent_info, "");
    lv_obj_set_width(s_parent_info, 232);
    lv_label_set_long_mode(s_parent_info, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_parent_info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_parent_info, &f16, 0);
    lv_obj_set_style_text_color(s_parent_info, C_CREAM, 0);
    lv_obj_align(s_parent_info, LV_ALIGN_CENTER, 0, 4);

    lv_obj_t *btn_ota = create_plush_text_btn(s_ptab_system, 188, 38, kStyleCarrot, "Kiểm tra OTA",
                                              C_INK_DARK, nullptr, &f16, 19, 3, 10);
    lv_obj_align(btn_ota, LV_ALIGN_CENTER, 0, 42);
    lv_obj_add_event_cb(btn_ota, on_parent_check_ota, LV_EVENT_CLICKED, nullptr);

    /* Floating segmented pill tab dock cleanly inside kSafeR (never clipped by the bezel),
     * paired with 3 edge-reaching bottom hit zones for comfortable thumb taps. */
    lv_obj_t *dock = lv_obj_create(s_view_parent);
    lv_obj_remove_style_all(dock);
    lv_obj_set_size(dock, 194, 42);
    lv_obj_align(dock, LV_ALIGN_CENTER, 0, kParentDockY);
    lv_obj_set_style_radius(dock, 21, 0);
    lv_obj_set_style_bg_color(dock, C_CARD, 0);
    lv_obj_set_style_bg_opa(dock, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dock, 2, 0);
    lv_obj_set_style_border_color(dock, C_CARD_BORDER, 0);
    lv_obj_set_style_shadow_width(dock, 4, 0);
    lv_obj_set_style_shadow_ofs_y(dock, 3, 0);
    lv_obj_set_style_shadow_color(dock, C_CARD_SHADOW, 0);
    lv_obj_set_style_shadow_opa(dock, LV_OPA_COVER, 0);
    lv_obj_clear_flag(dock, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(dock, LV_OBJ_FLAG_SCROLLABLE);

    const char *tab_names[3] = {"Việc", "Ví", "Máy"};
    const int tab_vis_x[3] = {-62, 0, 62};
    const int tz0[3] = {-kCenter, -31, 33};
    const int tz1[3] = {-33, 31, kCenter};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *pill = lv_obj_create(dock);
        lv_obj_remove_style_all(pill);
        lv_obj_set_size(pill, 60, 32);
        lv_obj_set_style_radius(pill, 16, 0);
        lv_obj_set_style_bg_opa(pill, LV_OPA_TRANSP, 0);
        lv_obj_align(pill, LV_ALIGN_CENTER, tab_vis_x[i], 0);
        lv_obj_clear_flag(pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
        s_pbtn_tab_vis[i] = pill;

        lv_obj_t *tl = add_row_label(pill, tab_names[i], &f16, C_CREAM);
        lv_obj_center(tl);
        s_pbtn_tab_lbl[i] = tl;

        /* Invisible hit zone spanning down to the screen edge */
        lv_obj_t *hz = lv_obj_create(s_view_parent);
        lv_obj_remove_style_all(hz);
        lv_obj_set_pos(hz, kCenter + tz0[i], kCenter + kParentTabHitTop);
        lv_obj_set_size(hz, tz1[i] - tz0[i], kCenter - kParentTabHitTop);
        lv_obj_add_flag(hz, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(hz, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(hz, on_any_btn_pressed, LV_EVENT_PRESSED, nullptr);
        lv_obj_add_event_cb(hz, on_parent_tab_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    build_page_dots(s_view_parent, 1, false, kSafeR - 22);
    select_parent_tab(0);
}

void refresh_parent_battery_widgets(const battery_state_t &bat)
{
    if (!s_p_bat_strip || !s_p_bat_card) return;
    BatIcon ico = select_battery_icon(bat, s_anim_tick);
    lv_color_t border_c = battery_border_color(bat);

    if (s_assets_ready) {
        lv_image_set_src(s_p_bat_strip_ico, &s_bat_ico_sm_dsc[ico]);
        lv_image_set_src(s_p_bat_card_ico, &s_bat_ico_lg_dsc[ico]);
    }
    lv_obj_set_style_border_color(s_p_bat_strip, border_c, 0);
    lv_obj_set_style_border_color(s_p_bat_card, border_c, 0);

    char strip_txt[64];
    char main_txt[48];
    char sub_txt[64];
    lv_color_t val_col = C_CREAM;

    if (!bat.valid) {
        snprintf(strip_txt, sizeof(strip_txt), "Đang đọc pin...");
        snprintf(main_txt, sizeof(main_txt), "Đang đọc pin...");
        snprintf(sub_txt, sizeof(sub_txt), "BQ27220 I2C 0x55");
    } else if (!bat.present || bat.level == BATTERY_LEVEL_NO_BATTERY) {
        snprintf(strip_txt, sizeof(strip_txt), "USB • Không pin");
        snprintf(main_txt, sizeof(main_txt), "Nguồn USB");
        snprintf(sub_txt, sizeof(sub_txt), "Không gắn pin");
        val_col = C_SKY;
    } else {
        float volts = (float)bat.voltage_mv / 1000.0f;
        const char *st_label = "Dùng pin";
        const char *st_short = "Pin";
        if (bat.level == BATTERY_LEVEL_CHARGING) {
            st_label = "Đang sạc";
            st_short = "Sạc";
            val_col = C_MINT;
        } else if (bat.level == BATTERY_LEVEL_FULL || bat.charge_done) {
            st_label = "Pin đầy";
            st_short = "Đầy";
            val_col = C_MINT;
        } else if (bat.level == BATTERY_LEVEL_CRITICAL) {
            st_label = "Rất yếu!";
            st_short = "Yếu!";
            val_col = C_CORAL;
        } else if (bat.level == BATTERY_LEVEL_LOW) {
            st_label = "Pin yếu";
            st_short = "Yếu";
            val_col = C_PEACH;
        }
        snprintf(strip_txt, sizeof(strip_txt), "%d%% • %.2fV • %s", bat.percent, volts, st_short);
        snprintf(main_txt, sizeof(main_txt), "%d%% • %s", bat.percent, st_label);

        char eta[20] = {};
        if (bat.charging && bat.time_to_full_min > 0) {
            format_eta_vn(bat.time_to_full_min, eta, sizeof(eta));
        } else if (!bat.usb_present && bat.time_to_empty_min > 0) {
            format_eta_vn(bat.time_to_empty_min, eta, sizeof(eta));
        }
        if (eta[0]) {
            snprintf(sub_txt, sizeof(sub_txt), "%.2fV • %+dmA • %s", volts, bat.average_current_ma, eta);
        } else {
            snprintf(sub_txt, sizeof(sub_txt), "%.2fV • %+dmA", volts, bat.average_current_ma);
        }
    }

    lv_label_set_text(s_p_bat_strip_lbl, strip_txt);
    lv_obj_set_style_text_color(s_p_bat_strip_lbl, val_col, 0);
    lv_label_set_text(s_p_bat_card_main, main_txt);
    lv_obj_set_style_text_color(s_p_bat_card_main, val_col, 0);
    lv_label_set_text(s_p_bat_card_sub, sub_txt);
}

void refresh_parent_screen_content(const app_state_snapshot_t &snap)
{
    s_parent_pending_hdr = snap.pending_run.pending;
    update_parent_header();
    refresh_parent_battery_widgets(snap.battery);

    if (snap.pending_run.pending) {
        lv_obj_clear_flag(s_p_approve_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_p_active_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_p_launch_box, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_p_approve_lbl, snap.pending_run.task_name);
        char gbuf[24];
        snprintf(gbuf, sizeof(gbuf), "Tốt +%d", snap.pending_run.reward_carrots);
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
             "%s (%d dBm) • Loa %d%% • %d°",
             STORY_PAL_APP_VERSION,
             snap.ota_valid_marked ? "OTA OK" : "Chờ",
             tline,
             snap.wifi_connected ? snap.ip_str : "—",
             snap.rssi,
             snap.current_volume,
             snap.cfg.screen_rotation);
    lv_label_set_text(s_parent_info, sbuf);

    if (s_hold_action == HOLD_NONE) {
        if (s_parent_active_tab == 2) {
            /* Tab Máy already displays the big dedicated battery card -> show swipe hint on top strip */
            lv_obj_add_flag(s_p_bat_strip, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_parent_hold_hint, "Quẹt phải để về");
            lv_obj_set_style_text_color(s_parent_hold_hint, C_MUTED, 0);
            lv_obj_clear_flag(s_parent_hold_hint, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_clear_flag(s_p_bat_strip, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_parent_hold_hint, LV_OBJ_FLAG_HIDDEN);
        }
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
            /* Any physical touch resets the idle sleep countdown and snaps timers to fast */
            app_state_touch_activity();
            update_ui_timer_pacing(true, false);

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
                    s_swipe_handled = true;
                    s_swipe_suppress_until_us = now + kSwipeSuppressUs;
                    wake_brightness();
                    if (snap_play_paused()) {
                        /* Paused: swipe down = stop story & return home (no carrot spent);
                         * volume up/down only applies while actively playing. */
                        if (dy > 0) {
                            exit_story_to_idle();
                        }
                    } else {
                        /* Playing: swipe up = louder, swipe down = quieter */
                        adjust_volume_with_flash(dy < 0 ? 12 : -12);
                    }
                } else if (!story_gestures && ady >= kSwipeMinDx && ady * 10 > adx * 13) {
                    s_swipe_handled = true;
                    s_swipe_suppress_until_us = now + kSwipeSuppressUs;
                    wake_brightness();
                    if (dy < 0 && (cur == APP_MODE_IDLE || cur == APP_MODE_SLEEP) &&
                        !audio_player_is_active()) {
                        /* Home/Idle swipe UP -> Power Menu (Ngủ / Tắt nguồn) */
                        open_power_screen();
                    } else if (dy > 0 && cur == APP_MODE_POWER_MENU) {
                        /* Power Menu swipe DOWN -> return to Home */
                        close_power_screen();
                    }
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

    /* Press-and-hold filling confirmation ring (Parent actions + Power Off button) */
    if (s_hold_action != HOLD_NONE && !s_hold_fired) {
        app_mode_t cur_m = app_state_get_mode();
        bool valid_mode = (s_hold_action == HOLD_POWER_OFF)
                              ? (cur_m == APP_MODE_POWER_MENU)
                              : (cur_m == APP_MODE_PARENT_HOME);
        if (!valid_mode) {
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
        lv_color_t ring_col = positive ? kStyleMint.fill : kStyleRose.border;
        lv_obj_clear_flag(s_ring_arc, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_arc_width(s_ring_arc, 10, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(s_ring_arc, ring_col, LV_PART_INDICATOR);
        int sweep = (pct * 360) / 100;
        if (sweep < 8) sweep = 8;
        lv_arc_set_angles(s_ring_arc, 270, (270 + sweep) % 360);

        char hbuf[40];
        snprintf(hbuf, sizeof(hbuf), "Đang giữ... %d%%", pct);
        if (s_hold_action == HOLD_POWER_OFF) {
            if (s_power_sub) {
                lv_label_set_text(s_power_sub, hbuf);
                lv_obj_set_style_text_color(s_power_sub, C_CRIT_RED, 0);
            }
        } else {
            if (s_p_bat_strip) lv_obj_add_flag(s_p_bat_strip, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(s_parent_hold_hint, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_parent_hold_hint, hbuf);
            lv_obj_set_style_text_color(s_parent_hold_hint, ring_col, 0);
        }

        if (elapsed_ms >= hold_ms) {
            HoldAction act = s_hold_action;
            s_hold_fired = true;
            cancel_parent_hold();
            execute_hold_action(act);
        }
    }
}

/* ---- 25 FPS (40 ms) active / 1-2.5 Hz idle Face Animation & State Machine Tick ---- */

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
    bool mode_changed = (snap.mode != s_last_mode);
    if (mode_changed) {
        s_last_mode = snap.mode;
        s_mode_entered_us = now;
        if (snap.mode != APP_MODE_PARENT_HOME && snap.mode != APP_MODE_POWER_MENU) cancel_parent_hold();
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

    /* Connectivity indicator dot inside top safe rim (dirty-checked) */
    lv_color_t dot_c = snap.backend_ok ? C_MINT : (snap.wifi_connected ? C_PEACH : C_CORAL);
    set_status_dot_color_if(dot_c);

    /* Floating notice pill */
    if (snap.notice_text[0] && now < snap.notice_until_us) {
        if (lv_obj_has_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN) ||
            strcmp(lv_label_get_text(s_notice_lbl), snap.notice_text) != 0) {
            lv_label_set_text(s_notice_lbl, snap.notice_text);
        }
        if (lv_obj_has_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_clear_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_notice_pill);
        }
    } else {
        set_obj_hidden(s_notice_pill, true);
    }

    /* Story-switch lower-half overlay */
    bool switch_open = (snap.mode == APP_MODE_PLAYING && snap.story_turn.switch_confirm_open);
    if (switch_open) {
        if (lv_obj_has_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN)) {
            char wbuf[32];
            snprintf(wbuf, sizeof(wbuf), "Còn %d", snap.wallet.carrots);
            lv_label_set_text(s_switch_wallet_lbl, wbuf);
            lv_obj_clear_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_switch_modal);
            lv_obj_move_foreground(s_ring_arc);
            lv_obj_move_foreground(s_status_dot);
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
    bool bat_crit = snap.battery.valid && snap.battery.present && !snap.battery.usb_present &&
                    snap.battery.level == BATTERY_LEVEL_CRITICAL;
    bool bat_low = snap.battery.valid && snap.battery.present && !snap.battery.usb_present &&
                   snap.battery.level == BATTERY_LEVEL_LOW;

    if (snap.mode == APP_MODE_PARENT_HOME) {
        update_ui_timer_pacing(true, false);
        set_obj_hidden(s_power_layer, true);
        set_obj_hidden(s_ring_arc, false);
        apply_brightness(bat_crit ? kBrightCritical : (snap.power.on_battery ? kBrightBattery : kBrightNormal));
        apply_screen_bg(kDarkParentHex);
        set_ring_track_color_if(C_RING_TRACK_DARK);
        if (s_hold_action == HOLD_NONE) {
            set_ring_ind_width_if(8);
            lv_arc_set_angles(s_ring_arc, 0, 0);
        }
        if (s_anim_tick % 10 == 0) refresh_parent_screen_content(snap);
        return;
    }

    if (snap.mode == APP_MODE_OTA) {
        update_ui_timer_pacing(true, false);
        set_obj_hidden(s_power_layer, true);
        set_obj_hidden(s_ring_arc, false);
        apply_brightness(bat_crit ? kBrightCritical : (snap.power.on_battery ? kBrightBattery : kBrightNormal));
        apply_screen_bg(kDarkParentHex);
        set_ring_track_color_if(C_RING_TRACK_DARK);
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

    /* Power Menu overlay visibility */
    bool power_menu_open = (snap.mode == APP_MODE_POWER_MENU);
    if (s_power_layer) {
        if (power_menu_open) {
            if (lv_obj_has_flag(s_power_layer, LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_clear_flag(s_power_layer, LV_OBJ_FLAG_HIDDEN);
                lv_obj_move_foreground(s_power_layer);
                lv_obj_move_foreground(s_ring_arc);
                lv_obj_move_foreground(s_status_dot);
            }
        } else if (!lv_obj_has_flag(s_power_layer, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(s_power_layer, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* ---- Full-Screen Bunny Face Animation (25 FPS active / static+blinks idle on battery) ---- */
    set_ring_track_color_if(C_RING_TRACK_LIGHT);
    if (s_hold_action == HOLD_NONE) {
        set_ring_ind_width_if(7);
    }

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
    if (is_sleeping_face || snap.mode == APP_MODE_POWER_TRANSITION) {
        fur_hex = kFurNightHex;
    } else if (power_menu_open || face_vis == FACE_VISUAL_TALKING_NIGHT ||
               (face_vis == FACE_VISUAL_IDLE_AWAKE &&
                (slot == DAY_SLOT_EVENING || slot == DAY_SLOT_NIGHT))) {
        fur_hex = kFurEveningHex;
    }
    apply_screen_bg(fur_hex);

    /* Backlight dimming (on USB keeps full 88%; on battery uses 55% awake / 18% inactivity dim) */
    int base_bright = snap.power.on_battery ? kBrightBattery : kBrightNormal;
    int target_bright = base_bright;
    if (snap.mode == APP_MODE_POWER_TRANSITION) {
        target_bright = snap.power.on_battery ? 28 : 42;
    } else if (is_sleeping_face && snap.mode == APP_MODE_SLEEP) {
        target_bright = sinfo->sleep_brightness;
    } else if (is_talking_face && snap.mode == APP_MODE_PLAYING) {
        bool dim = !snap.play_paused && !switch_open &&
                   (now - snap.last_touch_us) >= kAutoDimAfterUs &&
                   (now - snap.play_started_us) >= kAutoDimAfterUs;
        target_bright = dim ? kBrightDimPlay : base_bright;
    } else if (snap.power.on_battery && snap.power.mode == POWER_MODE_DIM &&
               (snap.mode == APP_MODE_IDLE || snap.mode == APP_MODE_SLEEP)) {
        target_bright = kBrightBatteryDim;
    }
    if (bat_crit && target_bright > kBrightCritical) {
        target_bright = kBrightCritical;
    }
    apply_brightness(target_bright);

    /* Battery power-saving pacing: use static idle frames with occasional blinks */
    bool notice_up = !lv_obj_has_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);
    bool resting_face = (is_sleeping_face || face_vis == FACE_VISUAL_IDLE_AWAKE) && !power_menu_open;
    bool battery_static_idle = snap.power.low_fps_idle && resting_face && !notice_up &&
                               !s_touch_down && s_hold_action == HOLD_NONE &&
                               now >= s_flash_until_us && now >= s_touch_gaze_until_us;

    /* Base expression per state */
    face_eye_t eye_l = FACE_EYE_OPEN;
    face_eye_t eye_r = FACE_EYE_OPEN;
    face_mouth_t mouth = FACE_MOUTH_SMILE;
    int blush_opa = 185; /* ~72% soft pink blush */
    bool allow_blink = true;
    bool allow_glance = !battery_static_idle;
    float forced_gx = 0.0f;
    float forced_gy = 0.0f;
    bool use_forced_gaze = false;
    int breath_dy = 0;

    bool flash_active = (now < s_flash_until_us);
    bool paused_ui = (snap.mode == APP_MODE_PLAYING && snap.play_paused && !switch_open);
    bool hint_visible = (is_talking_face && snap.mode == APP_MODE_PLAYING && !paused_ui &&
                         !switch_open && !flash_active && now < s_hint_until_us);

    /* Hide non-persistent props/overlays without toggling widgets that stay visible on idle. */
    if (!is_sleeping_face && snap.mode != APP_MODE_TASK_ACTIVE && snap.mode != APP_MODE_POWER_TRANSITION) {
        set_obj_hidden(s_prop_zzz, true);
    }
    if (snap.mode != APP_MODE_THINKING && snap.mode != APP_MODE_TASK_PENDING) {
        for (int i = 0; i < 3; i++) set_obj_hidden(s_prop_dots[i], true);
    }
    if (snap.mode != APP_MODE_TASK_ACTIVE) {
        set_obj_hidden(s_prop_eat_carrot, true);
        set_obj_hidden(s_prop_brush, true);
        set_obj_hidden(s_chin_timer, true);
        set_obj_hidden(s_chin_done_btn, true);
    }
    if (snap.mode != APP_MODE_TASK_RESULT) {
        for (int i = 0; i < 5; i++) set_obj_hidden(s_prop_sparkles[i], true);
    }
    if (face_vis != FACE_VISUAL_IDLE_AWAKE || flash_active) {
        set_obj_hidden(s_chin_wallet, true);
    }
    if (snap.mode != APP_MODE_LISTENING) set_obj_hidden(s_listen_pill, true);
    if (snap.mode != APP_MODE_NO_CARROTS) {
        set_obj_hidden(s_top_caption, true);
        set_obj_hidden(s_home_seg, true);
    }
    if (!hint_visible) set_obj_hidden(s_play_hint, true);
    if (!is_sleeping_face && face_vis != FACE_VISUAL_IDLE_AWAKE && snap.mode != APP_MODE_TASK_PENDING) {
        set_obj_hidden(s_face_dots, true);
    }
    set_obj_hidden(s_mouth, false);
    if (!flash_active) set_obj_hidden(s_flash, true);

    /* Paused story -> two soft pastel bean buttons below smiling face (confirm takes priority) */
    if (paused_ui) {
        set_obj_hidden(s_pause_layer, false);
        set_obj_hidden(s_resume_pill, notice_up);
    } else {
        set_obj_hidden(s_pause_layer, true);
    }

    int face_dy = 0;
    if (paused_ui || power_menu_open) face_dy = kPausedFaceDy;
    else if (switch_open) face_dy = kSwitchFaceDy;
    else if (snap.mode == APP_MODE_TASK_ACTIVE || snap.mode == APP_MODE_NO_CARROTS) face_dy = kTaskFaceDy;
    else if (hint_visible) face_dy = kHintFaceDy;
    else if (snap.mode == APP_MODE_LISTENING) face_dy = kListenFaceDy;

    /* Update compact top battery pill on idle/sleep (dirty-checked so idle causes 0 redraws) */
    bool show_bat_pill = false;
    if (snap.battery.valid && !notice_up) {
        if (is_sleeping_face || face_vis == FACE_VISUAL_IDLE_AWAKE) {
            show_bat_pill = true;
        } else if (snap.mode == APP_MODE_PLAYING && !paused_ui && !switch_open && (bat_low || bat_crit)) {
            show_bat_pill = true;
        }
    }
    if (show_bat_pill && s_bat_pill) {
        BatIcon bico = select_battery_icon(snap.battery, s_anim_tick);
        char btxt[16];
        if (!snap.battery.present || snap.battery.level == BATTERY_LEVEL_NO_BATTERY) {
            snprintf(btxt, sizeof(btxt), "USB");
        } else {
            snprintf(btxt, sizeof(btxt), "%d%%", snap.battery.percent);
        }
        if (s_assets_ready && bico != s_last_bat_pill_ico) {
            s_last_bat_pill_ico = bico;
            lv_image_set_src(s_bat_pill_ico, &s_bat_ico_sm_dsc[bico]);
        }
        if (strcmp(btxt, s_last_bat_pill_txt) != 0) {
            utf8_copy(s_last_bat_pill_txt, sizeof(s_last_bat_pill_txt), btxt);
            lv_label_set_text(s_bat_pill_lbl, btxt);
        }
        lv_color_t border_c = battery_border_color(snap.battery);
        uint32_t border_u = lv_color_to_u32(border_c);
        if (border_u != s_last_bat_border_u32) {
            s_last_bat_border_u32 = border_u;
            lv_obj_set_style_border_color(s_bat_pill, border_c, 0);
        }
        lv_color_t txt_c = C_INK;
        if (bat_crit) txt_c = C_CRIT_RED;
        else if (bat_low) txt_c = C_ORANGE;
        else if (!snap.battery.present) txt_c = C_INK_SOFT;
        uint32_t txt_u = lv_color_to_u32(txt_c);
        if (txt_u != s_last_bat_txt_u32) {
            s_last_bat_txt_u32 = txt_u;
            lv_obj_set_style_text_color(s_bat_pill_lbl, txt_c, 0);
        }
        lv_opa_t pill_opa = LV_OPA_90;
        if (bat_crit) {
            pill_opa = ((s_anim_tick / 10) % 2 == 0) ? LV_OPA_COVER : LV_OPA_60;
        } else if (is_sleeping_face) {
            pill_opa = LV_OPA_70;
        }
        if ((int)pill_opa != s_last_bat_opa) {
            s_last_bat_opa = (int)pill_opa;
            lv_obj_set_style_opa(s_bat_pill, pill_opa, 0);
        }
        set_obj_hidden(s_bat_pill, false);
    } else {
        set_obj_hidden(s_bat_pill, true);
    }

    bool show_chin_caption = false;
    const char *want_chin_txt = nullptr;
    int want_chin_y = 70;

    if (is_sleeping_face) {
        set_obj_hidden(s_ring_arc, true);
        set_obj_hidden(s_face_dots, false);

        eye_l = eye_r = FACE_EYE_CLOSED;
        blush_opa = 120;
        allow_blink = false;
        allow_glance = false;
        /* Keep sleeping face static on battery to eliminate QSPI redraws; gentle float on USB */
        set_obj_hidden(s_prop_zzz, false);
        if (!battery_static_idle) {
            breath_dy = (int)(3.0f * sinf((float)s_anim_tick * 0.06f));
            lv_obj_align(s_prop_zzz, LV_ALIGN_CENTER, 76, -78 - ((s_anim_tick / 12) % 3) * 4);
        }
    } else if (face_vis == FACE_VISUAL_IDLE_AWAKE) {
        set_obj_hidden(s_face_dots, false);

        if (bat_crit) {
            /* Critical (<8%): sleepy/hungry bunny + subtle coral warning ring */
            eye_l = FACE_EYE_SAD_L;
            eye_r = FACE_EYE_SAD_R;
            mouth = FACE_MOUTH_SOFT_SAD;
            blush_opa = 115;
            set_obj_hidden(s_ring_arc, false);
            lv_obj_set_style_arc_color(s_ring_arc, C_CORAL, LV_PART_INDICATOR);
            lv_arc_set_angles(s_ring_arc, 0, 360);
        } else {
            set_obj_hidden(s_ring_arc, true);
            if (bat_low && ((s_anim_tick % 1125) < 200)) {
                /* Low (<20%): occasionally show a gentle sleepy/hungry face (8s every 45s) */
                eye_l = eye_r = FACE_EYE_HALF;
                mouth = FACE_MOUTH_SOFT_SAD;
                blush_opa = 140;
            } else if (slot == DAY_SLOT_MORNING) {
                eye_l = eye_r = FACE_EYE_WIDE;
                blush_opa = 205;
            } else if (slot == DAY_SLOT_EVENING || slot == DAY_SLOT_NIGHT) {
                eye_l = eye_r = FACE_EYE_HALF;
                blush_opa = 160;
            } else {
                eye_l = eye_r = FACE_EYE_OPEN;
            }
        }
        if (!flash_active) {
            if (s_last_chin_wallet_y != 100) {
                s_last_chin_wallet_y = 100;
                lv_obj_align(s_chin_wallet, LV_ALIGN_CENTER, 0, 100);
            }
            set_obj_hidden(s_chin_wallet, false);
        }
        if (!snap.backend_ok) {
            show_chin_caption = true;
            want_chin_txt = snap.wifi_connected ? "Đang nối máy chủ..." : "Đang nối Wi-Fi...";
            want_chin_y = 70;
        } else if (bat_crit) {
            show_chin_caption = true;
            want_chin_txt = "Cắm sạc cho Thỏ nhé!";
            want_chin_y = 70;
        } else if (bat_low && ((s_anim_tick % 1125) < 200)) {
            show_chin_caption = true;
            want_chin_txt = "Thỏ hơi đói pin...";
            want_chin_y = 70;
        }
    } else {
        set_obj_hidden(s_ring_arc, false);
    }

    if (show_chin_caption && want_chin_txt) {
        if (strcmp(s_last_chin_cap_txt, want_chin_txt) != 0) {
            utf8_copy(s_last_chin_cap_txt, sizeof(s_last_chin_cap_txt), want_chin_txt);
            lv_label_set_text(s_chin_caption, want_chin_txt);
        }
        if (s_last_chin_cap_y != want_chin_y) {
            s_last_chin_cap_y = want_chin_y;
            lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, want_chin_y);
        }
        set_obj_hidden(s_chin_caption, false);
    } else if (is_sleeping_face || face_vis == FACE_VISUAL_IDLE_AWAKE) {
        set_obj_hidden(s_chin_caption, true);
    } else {
        /* Active modes manage s_chin_caption directly below; reset cache so updates apply. */
        s_last_chin_cap_txt[0] = '\0';
        s_last_chin_cap_y = 9999;
        set_obj_hidden(s_chin_caption, true);
    }

    if (is_talking_face) {
        eye_l = eye_r = (face_vis == FACE_VISUAL_TALKING_NIGHT) ? FACE_EYE_HALF : FACE_EYE_OPEN;
        mouth = (snap.play_paused || switch_open) ? FACE_MOUTH_SMILE : mouth_from_speak_level(speak_lvl);
        blush_opa = (face_vis == FACE_VISUAL_TALKING_NIGHT) ? 170 : 195;
        lv_obj_set_style_arc_color(s_ring_arc, C_PEACH, LV_PART_INDICATOR);
        int sweep = (int)snap.play_progress_pct * 360 / 100;
        lv_arc_set_angles(s_ring_arc, 270, (270 + (sweep > 0 ? sweep : 4)) % 360);

        if (paused_ui || switch_open) {
            /* Full smiling bunny face looks softly down at the two pastel bean choices */
            use_forced_gaze = true;
            forced_gx = 0.0f;
            forced_gy = 4.0f;
        } else if (hint_visible) {
            lv_obj_clear_flag(s_play_hint, LV_OBJ_FLAG_HIDDEN);
        } else if (!flash_active && snap.story_title[0]) {
            lv_label_set_text(s_chin_caption, snap.story_title);
            lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 108);
            lv_obj_clear_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
        }
    } else if (snap.mode == APP_MODE_LISTENING) {
        eye_l = eye_r = FACE_EYE_WIDE;
        mouth = FACE_MOUTH_OH;
        blush_opa = 210;
        allow_glance = false;
        int sweep = 36 + (int)snap.mic_level * 324 / 100;
        int start = (270 - sweep / 2 + 360) % 360;
        lv_obj_set_style_arc_color(s_ring_arc, (s_anim_tick / 10) % 2 ? C_MINT : C_SKY, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, start, (start + sweep) % 360);
        lv_obj_clear_flag(s_listen_pill, LV_OBJ_FLAG_HIDDEN);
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
            lv_obj_align(s_prop_eat_carrot, LV_ALIGN_CENTER, 60, 10 - ((s_anim_tick / 6) % 2) * 5);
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
        lv_label_set_text(s_top_caption, is_cap ? "Hôm nay đủ rồi!" : "Hết cà rốt!");
        lv_obj_clear_flag(s_top_caption, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(s_home_seg, LV_OBJ_FLAG_HIDDEN);
    } else if (snap.mode == APP_MODE_POWER_MENU) {
        /* Cozy yawning bunny face while choosing Ngủ or Tắt nguồn */
        eye_l = eye_r = FACE_EYE_HALF;
        mouth = ((s_anim_tick / 36) % 3 == 0) ? FACE_MOUTH_SMILE : FACE_MOUTH_YAWN;
        blush_opa = 150;
        allow_glance = false;
        use_forced_gaze = true;
        forced_gx = 0.0f;
        forced_gy = 3.0f;
        if (s_hold_action == HOLD_NONE) {
            lv_obj_add_flag(s_ring_arc, LV_OBJ_FLAG_HIDDEN);
            lv_arc_set_angles(s_ring_arc, 0, 0);
        }
    } else if (snap.mode == APP_MODE_POWER_TRANSITION) {
        /* Short goodbye / falling-asleep transition before hardware sleep / power off */
        bool is_crit_off = (snap.power.transition_kind == POWER_TRANSITION_CRITICAL_OFF);
        bool is_off = (snap.power.transition_kind == POWER_TRANSITION_POWEROFF);
        eye_l = eye_r = FACE_EYE_CLOSED;
        mouth = is_crit_off ? FACE_MOUTH_SOFT_SAD : FACE_MOUTH_SMILE;
        blush_opa = 115;
        allow_blink = false;
        allow_glance = false;
        breath_dy = (int)(3.0f * sinf((float)s_anim_tick * 0.08f));
        lv_obj_clear_flag(s_prop_zzz, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(s_prop_zzz, LV_ALIGN_CENTER, 76, -78 - ((s_anim_tick / 10) % 3) * 4);
        lv_obj_add_flag(s_ring_arc, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(s_chin_caption,
                          is_crit_off ? "Pin cạn! Cắm sạc nhé!"
                                      : (is_off ? "Tạm biệt bé nhé!" : "Thỏ đi ngủ đây..."));
        lv_obj_align(s_chin_caption, LV_ALIGN_CENTER, 0, 96);
        lv_obj_clear_flag(s_chin_caption, LV_OBJ_FLAG_HIDDEN);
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
                int b_lo = battery_static_idle ? 5000 : 2600;
                int b_hi = battery_static_idle ? 9000 : 5400;
                s_next_blink_us = now + (s_double_blink_queued
                                             ? 180000LL
                                             : (int64_t)rand_range(b_lo, b_hi) * 1000LL);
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

    /* Cute random nose twitch (skipped in battery static idle to avoid unnecessary QSPI flushes) */
    int nose_dy = 0;
    if (!is_sleeping_face && !battery_static_idle) {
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

    /* Apply face sprites & positions cleanly (full face stays visible on all screens) */
    set_eyes(eye_l, eye_r);
    set_mouth(mouth);

    int eye_base_y = -26 + face_dy + breath_dy;
    int gx_i = (int)lroundf(s_gaze_cur_x);
    int gy_i = (int)lroundf(s_gaze_cur_y) + eye_base_y;
    if (gx_i != s_last_eye_gx || gy_i != s_last_eye_gy) {
        s_last_eye_gx = gx_i;
        s_last_eye_gy = gy_i;
        lv_obj_align(s_eye_l, LV_ALIGN_CENTER, -56 + gx_i, gy_i);
        lv_obj_align(s_eye_r, LV_ALIGN_CENTER, 56 + gx_i, gy_i);
    }

    int ny_i = 4 + face_dy + breath_dy + nose_dy;
    int my_i = 34 + face_dy + breath_dy;
    if (ny_i != s_last_nose_y || my_i != s_last_mouth_y) {
        s_last_nose_y = ny_i;
        s_last_mouth_y = my_i;
        lv_obj_align(s_nose, LV_ALIGN_CENTER, 0, ny_i);
        lv_obj_align(s_mouth, LV_ALIGN_CENTER, 0, my_i);
        int cy_cheek = 18 + face_dy + breath_dy;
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

    /* Dynamically pace LVGL timers: fast (25 FPS) when active/animating, calm on battery idle/dim
     * so the ESP32-S3 spends >95% of idle time in esp_pm automatic light sleep. */
    bool gaze_settling = (fabsf(s_gaze_cur_x - target_gx) > 0.45f ||
                          fabsf(s_gaze_cur_y - target_gy) > 0.45f);
    bool need_fast_ui = !battery_static_idle || s_blink_start_us > 0 ||
                        s_nose_twitch_start_us > 0 || gaze_settling || bat_crit;
    bool is_dimmed = (snap.power.mode == POWER_MODE_DIM || is_sleeping_face);
    update_ui_timer_pacing(need_fast_ui, is_dimmed);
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
    lv_obj_set_style_arc_color(s_ring_arc, C_RING_TRACK_LIGHT, LV_PART_MAIN);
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
    build_power_layer(scr);
    /* Ring & status dot stay above screen layers so countdown, story progress and the 1.5 s
     * hold ring remain crisp and unobstructed. */
    lv_obj_move_foreground(s_ring_arc);
    lv_obj_move_foreground(s_status_dot);

    /* Floating notice pill inside upper safe area (wraps cleanly inside kSafeR) */
    s_notice_pill = lv_obj_create(scr);
    lv_obj_set_style_radius(s_notice_pill, 16, 0);
    lv_obj_set_style_bg_color(s_notice_pill, C_CARD, 0);
    lv_obj_set_style_bg_opa(s_notice_pill, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_notice_pill, 2, 0);
    lv_obj_set_style_border_color(s_notice_pill, kStyleCarrot.border, 0);
    lv_obj_set_style_pad_hor(s_notice_pill, 12, 0);
    lv_obj_set_style_pad_ver(s_notice_pill, 6, 0);
    lv_obj_set_size(s_notice_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(s_notice_pill, 196, 0);
    lv_obj_align(s_notice_pill, LV_ALIGN_CENTER, 0, -(kSafeR - 54));
    lv_obj_clear_flag(s_notice_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);

    s_notice_lbl = lv_label_create(s_notice_pill);
    lv_label_set_text(s_notice_lbl, "");
    lv_obj_set_style_max_width(s_notice_lbl, 168, 0);
    lv_label_set_long_mode(s_notice_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_notice_lbl, LV_TEXT_ALIGN_CENTER, 0);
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

    /* Bind LVGL millisecond tick directly to hardware esp_timer (1 ms accuracy, 0 wakeups). */
    lv_tick_set_cb(lv_tick_esp_timer_ms);

    apply_brightness(kBrightNormal);
    s_ui_timer = lv_timer_create(ui_tick_cb, 40, nullptr);          /* 25 FPS active / 1-2.5 Hz idle */
    s_gesture_timer = lv_timer_create(gesture_hold_tick_cb, 30, nullptr); /* 33 Hz active / 8-12 Hz idle */
}
