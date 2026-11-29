/* SPDX-License-Identifier: Apache-2.0
 * Round 360x360 LVGL 9 UI: Bé Thỏ Pixel Art, Time-of-Day Scenes & Nhiệm Vụ Của Bé Thỏ (v0.4.1).
 * Parent screen opens via horizontal swipe left from Home/Idle (swipe right to return),
 * with discoverable page dots and configurable press-and-hold filling ring on sensitive actions. */
#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_state.h"
#include "assets/bunny_sprites.h"
#include "audio_player.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
#include "mission_mgr.h"
#include "ota_updater.h"
#include "sdkconfig.h"
#include "time_of_day.h"
#include "voice_vad.h"

LV_FONT_DECLARE(font_vn_16);
LV_FONT_DECLARE(font_vn_20);

static const char *TAG = "ui";

namespace {

constexpr int kScreen = 360;
constexpr int kBrightNormal = 88;
constexpr int kBrightDimPlay = 20;
constexpr int64_t kAutoDimAfterUs = 25LL * 1000000LL;
constexpr int kSwipeMinDx = 54;
constexpr int kSwipeSuppressDx = 28;
constexpr int64_t kSwipeSuppressUs = 380000LL;

constexpr int kBunnyScaleLarge = 4;  /* 36 * 4 = 144x144 */
constexpr int kBunnyScalePlay = 3;   /* 36 * 3 = 108x108 */
constexpr int kIconScale = 2;        /* 12 * 2 = 24x24 */

/* Pastel night-sky palette */
const lv_color_t C_BG = lv_color_hex(0x1A1D3A);
const lv_color_t C_CARD = lv_color_hex(0x262B52);
const lv_color_t C_CARD_SOFT = lv_color_hex(0x313766);
const lv_color_t C_PEACH = lv_color_hex(0xFFB47B);
const lv_color_t C_PINK = lv_color_hex(0xF9A8D4);
const lv_color_t C_MINT = lv_color_hex(0x6EE7B7);
const lv_color_t C_SKY = lv_color_hex(0x7DD3FC);
const lv_color_t C_LAVENDER = lv_color_hex(0xC4B5FD);
const lv_color_t C_CORAL = lv_color_hex(0xFCA5A5);
const lv_color_t C_GOLD = lv_color_hex(0xFEF08A);
const lv_color_t C_CREAM = lv_color_hex(0xFFF7ED);
const lv_color_t C_MUTED = lv_color_hex(0xA5B4FC);

lv_font_t f16;
lv_font_t f20;

/* PSRAM-backed animated Bé Thỏ pixel sprites & icons */
lv_image_dsc_t s_bunny_large[BUNNY_STATE_COUNT][BUNNY_FRAMES_PER_STATE];
lv_image_dsc_t s_bunny_play[BUNNY_FRAMES_PER_STATE];
lv_image_dsc_t s_icons[BUNNY_ICON_COUNT];
bool s_sprites_ready = false;

/* Shared outer 360-degree ring + status notice */
lv_obj_t *s_ring_arc = nullptr;
lv_obj_t *s_status_dot = nullptr;
lv_obj_t *s_notice_pill = nullptr;
lv_obj_t *s_notice_lbl = nullptr;

/* Mode containers */
lv_obj_t *s_view_idle = nullptr;
lv_obj_t *s_view_listen = nullptr;
lv_obj_t *s_view_think = nullptr;
lv_obj_t *s_view_play = nullptr;
lv_obj_t *s_view_reject = nullptr;
lv_obj_t *s_view_sleep = nullptr;
lv_obj_t *s_view_ota = nullptr;
lv_obj_t *s_view_task_active = nullptr;
lv_obj_t *s_view_task_pending = nullptr;
lv_obj_t *s_view_task_result = nullptr;
lv_obj_t *s_view_no_carrots = nullptr;
lv_obj_t *s_view_parent = nullptr;

/* Dynamic bunny image widgets */
lv_obj_t *s_img_idle = nullptr;
lv_obj_t *s_img_listen = nullptr;
lv_obj_t *s_img_think = nullptr;
lv_obj_t *s_img_play = nullptr;
lv_obj_t *s_img_reject = nullptr;
lv_obj_t *s_img_sleep = nullptr;
lv_obj_t *s_img_task = nullptr;
lv_obj_t *s_img_pending = nullptr;
lv_obj_t *s_img_result = nullptr;
lv_obj_t *s_img_nocarrot = nullptr;

/* Idle & Sleep labels + wallet pills */
lv_obj_t *s_idle_title = nullptr;
lv_obj_t *s_idle_sub = nullptr;
lv_obj_t *s_idle_wallet_carrots = nullptr;
lv_obj_t *s_idle_wallet_stars = nullptr;
lv_obj_t *s_sleep_clock = nullptr;
lv_obj_t *s_sleep_title = nullptr;
lv_obj_t *s_sleep_sub = nullptr;
lv_obj_t *s_sleep_wallet_carrots = nullptr;
lv_obj_t *s_sleep_wallet_stars = nullptr;

/* Playback / listen / think / reject / OTA labels */
lv_obj_t *s_listen_pulse = nullptr;
lv_obj_t *s_think_lbl = nullptr;
lv_obj_t *s_play_title = nullptr;
lv_obj_t *s_play_status = nullptr;
lv_obj_t *s_play_pause_ico = nullptr;
lv_obj_t *s_play_pause_cap = nullptr;
lv_obj_t *s_reject_lbl = nullptr;
lv_obj_t *s_ota_pct_lbl = nullptr;
lv_obj_t *s_ota_ver_lbl = nullptr;

/* Mission views widgets */
lv_obj_t *s_task_title = nullptr;
lv_obj_t *s_task_timer = nullptr;
lv_obj_t *s_task_sub = nullptr;

lv_obj_t *s_pend_task_lbl = nullptr;

lv_obj_t *s_res_title = nullptr;
lv_obj_t *s_res_badge = nullptr;
lv_obj_t *s_res_badge_lbl = nullptr;
lv_obj_t *s_res_sub = nullptr;

lv_obj_t *s_nc_title = nullptr;
lv_obj_t *s_nc_sub = nullptr;
lv_obj_t *s_nc_suggest = nullptr;

/* Story-switch confirmation overlay */
lv_obj_t *s_switch_modal = nullptr;
lv_obj_t *s_switch_wallet_lbl = nullptr;

/* Full-screen Parent screen widgets (3 tabs: Việc, Ví, Máy) */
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

/* Horizontal swipe gesture tracker */
bool s_touch_down = false;
bool s_swipe_handled = false;
int32_t s_touch_start_x = 0;
int32_t s_touch_start_y = 0;
int64_t s_swipe_suppress_until_us = 0;

/* Sensitive Parent action press-and-hold (configurable, default 1.5s) */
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

app_mode_t s_last_mode = (app_mode_t)-1;
day_slot_t s_last_sleep_slot = (day_slot_t)-1;
day_slot_t s_last_idle_slot = (day_slot_t)-1;
bool s_last_idle_backend_ok = false;
bool s_last_idle_wifi_ok = false;
int s_last_clock_hm = -2;
int s_last_wallet_c = -1;
int s_last_wallet_s = -1;
int s_last_wallet_spc = -1;
uint32_t s_last_bg_hex = 0x1A1D3A;
int s_last_brightness = -1;
int s_anim_tick = 0;
int s_last_sprite_frame = -1;
int s_last_bunny_state = -1;

bool is_swipe_suppressed(void)
{
    return esp_timer_get_time() < s_swipe_suppress_until_us;
}

bool expand_indexed_bitmap(const uint8_t *src_px, int src_size, int scale, lv_image_dsc_t *dst)
{
    int w = src_size * scale;
    size_t n = (size_t)w * (size_t)w;
    size_t bytes = n * 3; /* RGB565A8: w*h*2 RGB565 + w*h alpha */
    auto *buf = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return false;

    auto *rgb = (uint16_t *)buf;
    uint8_t *alpha = buf + n * 2;
    for (int y = 0; y < w; y++) {
        const uint8_t *row = src_px + (y / scale) * src_size;
        for (int x = 0; x < w; x++) {
            uint8_t idx = row[x / scale];
            if (idx >= BUNNY_PALETTE_SIZE) idx = 0;
            rgb[y * w + x] = kBunnyPal565[idx];
            alpha[y * w + x] = kBunnyAlpha[idx];
        }
    }

    memset(dst, 0, sizeof(*dst));
    dst->header.magic = LV_IMAGE_HEADER_MAGIC;
    dst->header.cf = LV_COLOR_FORMAT_RGB565A8;
    dst->header.w = (uint32_t)w;
    dst->header.h = (uint32_t)w;
    dst->header.stride = (uint32_t)(w * 2);
    dst->data_size = (uint32_t)bytes;
    dst->data = buf;
    return true;
}

void init_bunny_sprites(void)
{
    if (s_sprites_ready) return;
    size_t total_bytes = 0;
    for (int st = 0; st < BUNNY_STATE_COUNT; st++) {
        for (int f = 0; f < BUNNY_FRAMES_PER_STATE; f++) {
            if (!expand_indexed_bitmap(kBunnyFrames[st][f], BUNNY_SRC_SIZE, kBunnyScaleLarge,
                                       &s_bunny_large[st][f])) {
                ESP_LOGE(TAG, "PSRAM OOM expanding bunny state=%d frame=%d", st, f);
                return;
            }
            total_bytes += s_bunny_large[st][f].data_size;
        }
    }
    for (int f = 0; f < BUNNY_FRAMES_PER_STATE; f++) {
        if (!expand_indexed_bitmap(kBunnyFrames[BUNNY_STATE_PLAYING][f], BUNNY_SRC_SIZE,
                                   kBunnyScalePlay, &s_bunny_play[f])) {
            ESP_LOGE(TAG, "PSRAM OOM expanding playing bunny frame=%d", f);
            return;
        }
        total_bytes += s_bunny_play[f].data_size;
    }
    for (int ic = 0; ic < BUNNY_ICON_COUNT; ic++) {
        if (!expand_indexed_bitmap(kBunnyIcons[ic], BUNNY_ICON_SIZE, kIconScale, &s_icons[ic])) {
            ESP_LOGE(TAG, "PSRAM OOM expanding icon=%d", ic);
            return;
        }
        total_bytes += s_icons[ic].data_size;
    }
    s_sprites_ready = true;
    ESP_LOGI(TAG, "Bé Thỏ pixel sprites & icons ready in PSRAM (%u KB, free PSRAM=%u KB)",
             (unsigned)(total_bytes / 1024),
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

lv_obj_t *create_bunny_image(lv_obj_t *parent, const lv_image_dsc_t *src, int y_offset)
{
    lv_obj_t *img = lv_image_create(parent);
    if (s_sprites_ready && src && src->data) {
        lv_image_set_src(img, src);
    }
    lv_obj_align(img, LV_ALIGN_CENTER, 0, y_offset);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    return img;
}

lv_obj_t *create_circle_btn(lv_obj_t *parent, int size, lv_color_t bg, const char *symbol,
                            lv_color_t fg, const lv_font_t *font)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, size, size);
    lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_shadow_width(btn, 14, 0);
    lv_obj_set_style_shadow_color(btn, bg, 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_30, 0);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, symbol);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, fg, 0);
    lv_obj_center(lbl);
    return btn;
}

lv_obj_t *create_pill_btn(lv_obj_t *parent, int w, int h, lv_color_t bg, const char *text,
                          lv_color_t fg, lv_obj_t **lbl_out = nullptr)
{
    lv_obj_t *btn = lv_button_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_radius(btn, h / 2, 0);
    lv_obj_set_style_bg_color(btn, bg, 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 4, 0);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, &f16, 0);
    lv_obj_set_style_text_color(lbl, fg, 0);
    lv_obj_center(lbl);
    if (lbl_out) *lbl_out = lbl;
    return btn;
}

/* Discoverable 2-page indicator dots at the bottom edge (page 0 = Home, page 1 = Parent) */
void build_page_dots(lv_obj_t *parent, int active_idx, int bottom_pad)
{
    lv_obj_t *bar = lv_obj_create(parent);
    lv_obj_remove_style_all(bar);
    lv_obj_set_size(bar, 36, 10);
    lv_obj_align(bar, LV_ALIGN_BOTTOM_MID, 0, -bottom_pad);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(bar, LV_OBJ_FLAG_CLICKABLE);

    for (int i = 0; i < 2; i++) {
        lv_obj_t *dot = lv_obj_create(bar);
        lv_obj_remove_style_all(dot);
        bool active = (i == active_idx);
        lv_obj_set_size(dot, active ? 16 : 7, 7);
        lv_obj_set_style_radius(dot, 4, 0);
        lv_obj_set_style_bg_color(dot, active ? C_PEACH : C_MUTED, 0);
        lv_obj_set_style_bg_opa(dot, active ? LV_OPA_COVER : LV_OPA_50, 0);
        lv_obj_align(dot, i == 0 ? LV_ALIGN_LEFT_MID : LV_ALIGN_RIGHT_MID, 0, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE);
    }
}

lv_obj_t *build_wallet_pill(lv_obj_t *parent, int top_y, lv_obj_t **carrots_lbl, lv_obj_t **stars_lbl)
{
    lv_obj_t *pill = lv_obj_create(parent);
    lv_obj_set_size(pill, 148, 30);
    lv_obj_align(pill, LV_ALIGN_TOP_MID, 0, top_y);
    lv_obj_set_style_radius(pill, 15, 0);
    lv_obj_set_style_bg_color(pill, C_CARD_SOFT, 0);
    lv_obj_set_style_bg_opa(pill, LV_OPA_80, 0);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_border_color(pill, C_PEACH, 0);
    lv_obj_set_style_border_opa(pill, LV_OPA_60, 0);
    lv_obj_set_style_pad_all(pill, 0, 0);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(pill, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *ic_c = lv_image_create(pill);
    if (s_sprites_ready) lv_image_set_src(ic_c, &s_icons[BUNNY_ICON_CARROT]);
    lv_obj_align(ic_c, LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_clear_flag(ic_c, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *lc = lv_label_create(pill);
    lv_label_set_text(lc, "5");
    lv_obj_set_style_text_font(lc, &f16, 0);
    lv_obj_set_style_text_color(lc, C_CREAM, 0);
    lv_obj_align(lc, LV_ALIGN_LEFT_MID, 38, 0);

    lv_obj_t *ic_s = lv_image_create(pill);
    if (s_sprites_ready) lv_image_set_src(ic_s, &s_icons[BUNNY_ICON_STAR]);
    lv_obj_align(ic_s, LV_ALIGN_LEFT_MID, 72, 0);
    lv_obj_clear_flag(ic_s, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *ls = lv_label_create(pill);
    lv_label_set_text(ls, "0/5");
    lv_obj_set_style_text_font(ls, &f16, 0);
    lv_obj_set_style_text_color(ls, C_GOLD, 0);
    lv_obj_align(ls, LV_ALIGN_LEFT_MID, 100, 0);

    *carrots_lbl = lc;
    *stars_lbl = ls;
    return pill;
}

bunny_state_t task_icon_to_bunny(task_icon_t ic)
{
    switch (ic) {
    case TASK_ICON_EAT:     return BUNNY_STATE_TASK_EAT;
    case TASK_ICON_BRUSH:   return BUNNY_STATE_TASK_BRUSH;
    case TASK_ICON_TIDY:    return BUNNY_STATE_TASK_TIDY;
    case TASK_ICON_BEDTIME: return BUNNY_STATE_TASK_BEDTIME;
    default:                return BUNNY_STATE_IDLE;
    }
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
    case HOLD_APPROVE_GOOD:
        mission_mgr_approve_pending("good");
        break;
    case HOLD_APPROVE_BAD:
        mission_mgr_approve_pending("bad");
        break;
    case HOLD_WALLET_PLUS:
        mission_mgr_adjust_wallet(1);
        mission_mgr_play_chime(MISSION_CHIME_BELL);
        break;
    case HOLD_WALLET_MINUS:
        mission_mgr_adjust_wallet(-1);
        mission_mgr_play_chime(MISSION_CHIME_BELL);
        break;
    default:
        break;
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
            lv_obj_set_style_text_color(lv_obj_get_child(s_pbtn_tab[i], 0), C_BG, 0);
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
        from_mode == APP_MODE_SLEEP || from_mode == APP_MODE_NO_CARROTS) {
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

/* ---- Event handlers ---- */

void on_tap_to_talk(lv_event_t *)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    voice_vad_trigger();
}

void on_toggle_pause(lv_event_t *)
{
    wake_brightness();
    audio_player_toggle_pause();
}

void on_next_story(lv_event_t *)
{
    wake_brightness();
    mission_mgr_request_next_story();
}

void on_vol_down(lv_event_t *)
{
    wake_brightness();
    audio_player_adjust_volume(-12);
}

void on_vol_up(lv_event_t *)
{
    wake_brightness();
    audio_player_adjust_volume(12);
}

void on_wake_from_sleep(lv_event_t *)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    app_state_set_mode(APP_MODE_IDLE);
}

void on_return_idle(lv_event_t *)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    app_state_set_mode(APP_MODE_IDLE);
}

void on_task_done_clicked(lv_event_t *)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    mission_mgr_finish_active_task();
}

void on_switch_yes(lv_event_t *)
{
    wake_brightness();
    mission_mgr_confirm_switch_yes();
}

void on_switch_no(lv_event_t *)
{
    wake_brightness();
    mission_mgr_confirm_switch_no();
}

void on_parent_tab_click(lv_event_t *e)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    select_parent_tab(idx);
}

void on_parent_check_ota(lv_event_t *)
{
    if (is_swipe_suppressed()) return;
    wake_brightness();
    close_parent_screen();
    app_state_set_notice("Đang kiểm tra bản cập nhật...", 2500);
    ota_updater_check_now();
}

/* Unified press-and-hold guard for sensitive parent actions (Tốt / Chưa tốt / +1 / -1) */
void on_sensitive_parent_btn(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    HoldAction act = (HoldAction)(intptr_t)lv_event_get_user_data(e);
    device_config_t cfg;
    app_state_get_config(&cfg);
    int hold_ms = cfg.parent_confirm_hold_ms;

    if (code == LV_EVENT_PRESSED) {
        wake_brightness();
        if (hold_ms <= 0) {
            /* Press-and-hold disabled on Parent Web UI: fire immediately on click instead */
            return;
        }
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

void refresh_parent_screen_content(const app_state_snapshot_t &snap)
{
    /* Tab 0: Missions / Approval */
    if (snap.pending_run.pending) {
        lv_obj_clear_flag(s_p_approve_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_p_active_box, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_p_launch_box, LV_OBJ_FLAG_HIDDEN);
        char buf[96];
        snprintf(buf, sizeof(buf), "Chờ duyệt:\n%s", snap.pending_run.task_name);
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
        snprintf(buf, sizeof(buf), "Đang chạy: %s\nCòn lại: %02d:%02d",
                 snap.active_run.task_name, rem / 60, rem % 60);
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

    /* Tab 1: Wallet */
    char wbuf[192];
    snprintf(wbuf, sizeof(wbuf),
             "Cà rốt: %d củ  •  Sao: %d/%d\n"
             "Lượt nghe hôm nay: %d / %d\n"
             "Chế độ: %s",
             snap.wallet.carrots,
             snap.wallet.stars,
             snap.wallet.stars_per_carrot > 0 ? snap.wallet.stars_per_carrot : 5,
             snap.wallet.turns_used_today,
             snap.wallet.daily_listening_cap > 0 ? snap.wallet.daily_listening_cap : 6,
             snap.wallet.onboarding_active ? "Tuần làm quen (không trừ)" : "Thường");
    lv_label_set_text(s_p_wallet_info, wbuf);

    /* Tab 2: System Info */
    int loc_h = -1, loc_m = -1;
    day_slot_t slot = time_of_day_current_slot(&snap.cfg.day_slots, &loc_h, &loc_m);
    const day_slot_info_t *sinfo = time_of_day_slot_info(slot);
    char time_line[40];
    if (loc_h >= 0 && loc_m >= 0) {
        snprintf(time_line, sizeof(time_line), "%02d:%02d (%s)", loc_h, loc_m, sinfo->vn_label);
    } else {
        snprintf(time_line, sizeof(time_line), "Chưa đồng bộ");
    }

    char sbuf[320];
    snprintf(sbuf, sizeof(sbuf),
             "v%s (%s) • %s\n"
             "IP: %s (%d dBm)\n"
             "Âm lượng: %d%% (max %d%%)\n"
             "Máy chủ: %s",
             STORY_PAL_APP_VERSION,
             snap.ota_valid_marked ? "OTA OK" : "Chờ xác nhận",
             time_line,
             snap.wifi_connected ? snap.ip_str : "Chưa có IP",
             snap.rssi,
             snap.current_volume,
             snap.cfg.max_volume,
             snap.backend_ok ? "Sẵn sàng" : "Chưa kết nối");
    lv_label_set_text(s_parent_info, sbuf);

    /* Hold instruction subtitle */
    if (s_hold_action == HOLD_NONE) {
        if (s_parent_active_tab == 1 || (s_parent_active_tab == 0 && snap.pending_run.pending)) {
            if (snap.cfg.parent_confirm_hold_ms > 0) {
                char hbuf[64];
                snprintf(hbuf, sizeof(hbuf), "Giữ %.1fs để xác nhận • Quẹt phải quay lại",
                         (float)snap.cfg.parent_confirm_hold_ms / 1000.0f);
                lv_label_set_text(s_parent_hold_hint, hbuf);
            } else {
                lv_label_set_text(s_parent_hold_hint, "Chạm để xác nhận • Quẹt phải quay lại");
            }
        } else {
            lv_label_set_text(s_parent_hold_hint, "Quẹt phải để quay về Bé Thỏ");
        }
        lv_obj_set_style_text_color(s_parent_hold_hint, C_MUTED, 0);
    }
}

void show_only_view(lv_obj_t *active)
{
    lv_obj_t *views[] = {
        s_view_idle, s_view_listen, s_view_think, s_view_play, s_view_reject,
        s_view_sleep, s_view_ota, s_view_task_active, s_view_task_pending,
        s_view_task_result, s_view_no_carrots, s_view_parent,
    };
    for (lv_obj_t *v : views) {
        if (v == active) lv_obj_clear_flag(v, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(v, LV_OBJ_FLAG_HIDDEN);
    }
}

/* ---- View Builders ---- */

void build_idle_view(lv_obj_t *scr)
{
    s_view_idle = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_idle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_view_idle, on_tap_to_talk, LV_EVENT_CLICKED, nullptr);

    build_wallet_pill(s_view_idle, 28, &s_idle_wallet_carrots, &s_idle_wallet_stars);
    s_img_idle = create_bunny_image(s_view_idle, &s_bunny_large[BUNNY_STATE_IDLE][0], -50);

    s_idle_title = lv_label_create(s_view_idle);
    lv_label_set_text(s_idle_title, "Bé Thỏ Kể Chuyện");
    lv_obj_set_width(s_idle_title, 260);
    lv_label_set_long_mode(s_idle_title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_idle_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_idle_title, &f20, 0);
    lv_obj_set_style_text_color(s_idle_title, C_CREAM, 0);
    lv_obj_align(s_idle_title, LV_ALIGN_CENTER, 0, 18);

    s_idle_sub = lv_label_create(s_view_idle);
    lv_label_set_text(s_idle_sub, "Chạm vào Bé Thỏ để nghe truyện nhé");
    lv_obj_set_width(s_idle_sub, 240);
    lv_label_set_long_mode(s_idle_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_idle_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_idle_sub, &f16, 0);
    lv_obj_set_style_text_color(s_idle_sub, C_MUTED, 0);
    lv_obj_align(s_idle_sub, LV_ALIGN_CENTER, 0, 48);

    lv_obj_t *mic_btn = create_circle_btn(
        s_view_idle, 62, C_PEACH, LV_SYMBOL_AUDIO, C_BG, &lv_font_montserrat_28);
    lv_obj_align(mic_btn, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_add_event_cb(mic_btn, on_tap_to_talk, LV_EVENT_CLICKED, nullptr);

    /* Discoverable page dots (Home = dot 0 active, Parent = dot 1) */
    build_page_dots(s_view_idle, 0, 12);
}

void build_listen_view(lv_obj_t *scr)
{
    s_view_listen = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_listen, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_view_listen, on_tap_to_talk, LV_EVENT_CLICKED, nullptr);

    s_listen_pulse = lv_obj_create(s_view_listen);
    lv_obj_remove_style_all(s_listen_pulse);
    lv_obj_set_size(s_listen_pulse, 156, 156);
    lv_obj_set_style_radius(s_listen_pulse, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_listen_pulse, C_MINT, 0);
    lv_obj_set_style_bg_opa(s_listen_pulse, LV_OPA_20, 0);
    lv_obj_align(s_listen_pulse, LV_ALIGN_CENTER, 0, -38);
    lv_obj_clear_flag(s_listen_pulse, LV_OBJ_FLAG_CLICKABLE);

    s_img_listen = create_bunny_image(s_view_listen, &s_bunny_large[BUNNY_STATE_LISTENING][0], -38);

    lv_obj_t *lbl = lv_label_create(s_view_listen);
    lv_label_set_text(lbl, "Thỏ đang nghe...");
    lv_obj_set_style_text_font(lbl, &f20, 0);
    lv_obj_set_style_text_color(lbl, C_CREAM, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 56);

    lv_obj_t *hint = lv_label_create(s_view_listen);
    lv_label_set_text(hint, "Nói xong hoặc chạm để gửi");
    lv_obj_set_style_text_font(hint, &f16, 0);
    lv_obj_set_style_text_color(hint, C_MUTED, 0);
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 86);
}

void build_think_view(lv_obj_t *scr)
{
    s_view_think = make_fullscreen_layer(scr);
    s_img_think = create_bunny_image(s_view_think, &s_bunny_large[BUNNY_STATE_THINKING][0], -42);

    s_think_lbl = lv_label_create(s_view_think);
    lv_label_set_text(s_think_lbl, "Thỏ đang tìm chuyện...");
    lv_obj_set_style_text_font(s_think_lbl, &f20, 0);
    lv_obj_set_style_text_color(s_think_lbl, C_CREAM, 0);
    lv_obj_align(s_think_lbl, LV_ALIGN_CENTER, 0, 52);

    lv_obj_t *sub = lv_label_create(s_view_think);
    lv_label_set_text(sub, "Bé đợi Thỏ một xíu nha");
    lv_obj_set_style_text_font(sub, &f16, 0);
    lv_obj_set_style_text_color(sub, C_MUTED, 0);
    lv_obj_align(sub, LV_ALIGN_CENTER, 0, 82);
}

void build_play_view(lv_obj_t *scr)
{
    s_view_play = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_play, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_view_play, [](lv_event_t *) { wake_brightness(); }, LV_EVENT_CLICKED, nullptr);

    s_play_status = lv_label_create(s_view_play);
    lv_label_set_text(s_play_status, "Đang kể chuyện");
    lv_obj_set_style_text_font(s_play_status, &f16, 0);
    lv_obj_set_style_text_color(s_play_status, C_PEACH, 0);
    lv_obj_align(s_play_status, LV_ALIGN_TOP_MID, 0, 32);

    s_play_title = lv_label_create(s_view_play);
    lv_label_set_text(s_play_title, "Truyện cổ tích");
    lv_obj_set_width(s_play_title, 232);
    lv_label_set_long_mode(s_play_title, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_style_text_align(s_play_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_play_title, &f20, 0);
    lv_obj_set_style_text_color(s_play_title, C_CREAM, 0);
    lv_obj_align(s_play_title, LV_ALIGN_TOP_MID, 0, 56);

    s_img_play = create_bunny_image(s_view_play, &s_bunny_play[0], -22);

    lv_obj_t *btn_vdown = create_circle_btn(
        s_view_play, 44, C_CARD_SOFT, LV_SYMBOL_MINUS, C_CREAM, &lv_font_montserrat_20);
    lv_obj_align(btn_vdown, LV_ALIGN_CENTER, -110, -22);
    lv_obj_add_event_cb(btn_vdown, on_vol_down, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_vup = create_circle_btn(
        s_view_play, 44, C_CARD_SOFT, LV_SYMBOL_PLUS, C_CREAM, &lv_font_montserrat_20);
    lv_obj_align(btn_vup, LV_ALIGN_CENTER, 110, -22);
    lv_obj_add_event_cb(btn_vup, on_vol_up, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_pause = create_circle_btn(
        s_view_play, 64, C_CARD_SOFT, LV_SYMBOL_PAUSE, C_CREAM, &lv_font_montserrat_28);
    lv_obj_align(btn_pause, LV_ALIGN_CENTER, -84, 72);
    lv_obj_add_event_cb(btn_pause, on_toggle_pause, LV_EVENT_CLICKED, nullptr);
    s_play_pause_ico = lv_obj_get_child(btn_pause, 0);

    lv_obj_t *btn_talk = create_circle_btn(
        s_view_play, 76, C_PEACH, LV_SYMBOL_AUDIO, C_BG, &lv_font_montserrat_28);
    lv_obj_align(btn_talk, LV_ALIGN_CENTER, 0, 72);
    lv_obj_add_event_cb(btn_talk, on_tap_to_talk, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_next = create_circle_btn(
        s_view_play, 64, C_CARD_SOFT, LV_SYMBOL_NEXT, C_CREAM, &lv_font_montserrat_28);
    lv_obj_align(btn_next, LV_ALIGN_CENTER, 84, 72);
    lv_obj_add_event_cb(btn_next, on_next_story, LV_EVENT_CLICKED, nullptr);

    s_play_pause_cap = lv_label_create(s_view_play);
    lv_label_set_text(s_play_pause_cap, "Dừng");
    lv_obj_set_style_text_font(s_play_pause_cap, &f16, 0);
    lv_obj_set_style_text_color(s_play_pause_cap, C_MUTED, 0);
    lv_obj_align(s_play_pause_cap, LV_ALIGN_CENTER, -84, 118);

    lv_obj_t *cap_talk = lv_label_create(s_view_play);
    lv_label_set_text(cap_talk, "Nói");
    lv_obj_set_style_text_font(cap_talk, &f16, 0);
    lv_obj_set_style_text_color(cap_talk, C_PEACH, 0);
    lv_obj_align(cap_talk, LV_ALIGN_CENTER, 0, 122);

    lv_obj_t *cap_next = lv_label_create(s_view_play);
    lv_label_set_text(cap_next, "Khác");
    lv_obj_set_style_text_font(cap_next, &f16, 0);
    lv_obj_set_style_text_color(cap_next, C_MUTED, 0);
    lv_obj_align(cap_next, LV_ALIGN_CENTER, 84, 118);
}

void build_reject_view(lv_obj_t *scr)
{
    s_view_reject = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_reject, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_view_reject, on_tap_to_talk, LV_EVENT_CLICKED, nullptr);

    s_img_reject = create_bunny_image(s_view_reject, &s_bunny_large[BUNNY_STATE_REJECT][0], -76);

    s_reject_lbl = lv_label_create(s_view_reject);
    lv_label_set_text(s_reject_lbl, "Thỏ chỉ kể chuyện cổ tích thôi nè!");
    lv_obj_set_width(s_reject_lbl, 260);
    lv_label_set_long_mode(s_reject_lbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_reject_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_reject_lbl, &f20, 0);
    lv_obj_set_style_text_color(s_reject_lbl, C_CREAM, 0);
    lv_obj_align(s_reject_lbl, LV_ALIGN_CENTER, 0, 32);

    lv_obj_t *hint = lv_label_create(s_view_reject);
    lv_label_set_text(hint, "Chạm để chọn chuyện cổ tích");
    lv_obj_set_style_text_font(hint, &f16, 0);
    lv_obj_set_style_text_color(hint, C_PEACH, 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -40);
}

void build_sleep_view(lv_obj_t *scr)
{
    const day_slot_info_t *neutral = time_of_day_slot_info(DAY_SLOT_UNKNOWN);

    s_view_sleep = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_sleep, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_view_sleep, on_wake_from_sleep, LV_EVENT_CLICKED, nullptr);

    s_sleep_clock = lv_label_create(s_view_sleep);
    lv_label_set_text(s_sleep_clock, "");
    lv_obj_set_style_text_font(s_sleep_clock, &f16, 0);
    lv_obj_set_style_text_color(s_sleep_clock, C_MUTED, 0);
    lv_obj_align(s_sleep_clock, LV_ALIGN_TOP_MID, 0, 26);
    lv_obj_add_flag(s_sleep_clock, LV_OBJ_FLAG_HIDDEN);

    build_wallet_pill(s_view_sleep, 48, &s_sleep_wallet_carrots, &s_sleep_wallet_stars);
    s_img_sleep = create_bunny_image(s_view_sleep, &s_bunny_large[neutral->sleep_bunny_state][0], -30);

    s_sleep_title = lv_label_create(s_view_sleep);
    lv_label_set_text(s_sleep_title, neutral->headline);
    lv_obj_set_width(s_sleep_title, 260);
    lv_label_set_long_mode(s_sleep_title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_sleep_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_sleep_title, &f20, 0);
    lv_obj_set_style_text_color(s_sleep_title, C_CREAM, 0);
    lv_obj_align(s_sleep_title, LV_ALIGN_CENTER, 0, 50);

    s_sleep_sub = lv_label_create(s_view_sleep);
    lv_label_set_text(s_sleep_sub, neutral->sleep_subtitle);
    lv_obj_set_width(s_sleep_sub, 240);
    lv_label_set_long_mode(s_sleep_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_sleep_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_sleep_sub, &f16, 0);
    lv_obj_set_style_text_color(s_sleep_sub, C_MUTED, 0);
    lv_obj_align(s_sleep_sub, LV_ALIGN_CENTER, 0, 86);

    build_page_dots(s_view_sleep, 0, 12);
}

void build_ota_view(lv_obj_t *scr)
{
    s_view_ota = make_fullscreen_layer(scr);

    lv_obj_t *lbl = lv_label_create(s_view_ota);
    lv_label_set_text(lbl, "Cập nhật phần mềm");
    lv_obj_set_style_text_font(lbl, &f20, 0);
    lv_obj_set_style_text_color(lbl, C_CREAM, 0);
    lv_obj_align(lbl, LV_ALIGN_CENTER, 0, -56);

    s_ota_pct_lbl = lv_label_create(s_view_ota);
    lv_label_set_text(s_ota_pct_lbl, "0%");
    lv_obj_set_style_text_font(s_ota_pct_lbl, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_ota_pct_lbl, C_SKY, 0);
    lv_obj_align(s_ota_pct_lbl, LV_ALIGN_CENTER, 0, 0);

    s_ota_ver_lbl = lv_label_create(s_view_ota);
    lv_label_set_text(s_ota_ver_lbl, "Đang tải...");
    lv_obj_set_style_text_font(s_ota_ver_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_ota_ver_lbl, C_MUTED, 0);
    lv_obj_align(s_ota_ver_lbl, LV_ALIGN_CENTER, 0, 52);
}

void build_task_active_view(lv_obj_t *scr)
{
    s_view_task_active = make_fullscreen_layer(scr);

    s_task_title = lv_label_create(s_view_task_active);
    lv_label_set_text(s_task_title, "Nhiệm vụ");
    lv_obj_set_style_text_font(s_task_title, &f20, 0);
    lv_obj_set_style_text_color(s_task_title, C_PEACH, 0);
    lv_obj_align(s_task_title, LV_ALIGN_TOP_MID, 0, 32);

    s_img_task = create_bunny_image(s_view_task_active, &s_bunny_large[BUNNY_STATE_TASK_EAT][0], -32);

    s_task_timer = lv_label_create(s_view_task_active);
    lv_label_set_text(s_task_timer, "00:00");
    lv_obj_set_style_text_font(s_task_timer, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(s_task_timer, C_CREAM, 0);
    lv_obj_align(s_task_timer, LV_ALIGN_CENTER, 0, 48);

    s_task_sub = lv_label_create(s_view_task_active);
    lv_label_set_text(s_task_sub, "Bé Thỏ làm cùng bé nha!");
    lv_obj_set_width(s_task_sub, 240);
    lv_label_set_long_mode(s_task_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_task_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_task_sub, &f16, 0);
    lv_obj_set_style_text_color(s_task_sub, C_MUTED, 0);
    lv_obj_align(s_task_sub, LV_ALIGN_CENTER, 0, 78);

    lv_obj_t *done_btn = create_pill_btn(s_view_task_active, 140, 42, C_MINT, "Xong rồi!", C_BG);
    lv_obj_align(done_btn, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_add_event_cb(done_btn, on_task_done_clicked, LV_EVENT_CLICKED, nullptr);
}

void build_task_pending_view(lv_obj_t *scr)
{
    s_view_task_pending = make_fullscreen_layer(scr);

    s_img_pending = create_bunny_image(s_view_task_pending, &s_bunny_large[BUNNY_STATE_THINKING][0], -62);

    lv_obj_t *hdr = lv_label_create(s_view_task_pending);
    lv_label_set_text(hdr, "Xong rồi! Chờ bố mẹ duyệt");
    lv_obj_set_width(hdr, 260);
    lv_label_set_long_mode(hdr, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(hdr, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(hdr, &f20, 0);
    lv_obj_set_style_text_color(hdr, C_GOLD, 0);
    lv_obj_align(hdr, LV_ALIGN_CENTER, 0, 20);

    s_pend_task_lbl = lv_label_create(s_view_task_pending);
    lv_label_set_text(s_pend_task_lbl, "Ăn cơm");
    lv_obj_set_style_text_font(s_pend_task_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_pend_task_lbl, C_CREAM, 0);
    lv_obj_align(s_pend_task_lbl, LV_ALIGN_CENTER, 0, 52);

    lv_obj_t *hint = lv_label_create(s_view_task_pending);
    lv_label_set_text(hint, "Quẹt trái để duyệt hoặc duyệt web");
    lv_obj_set_width(hint, 240);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(hint, &f16, 0);
    lv_obj_set_style_text_color(hint, C_MUTED, 0);
    lv_obj_align(hint, LV_ALIGN_CENTER, 0, 78);

    lv_obj_t *home_btn = create_pill_btn(s_view_task_pending, 148, 36, C_CARD_SOFT, "Về màn chính", C_CREAM);
    lv_obj_align(home_btn, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_add_event_cb(home_btn, on_return_idle, LV_EVENT_CLICKED, nullptr);

    build_page_dots(s_view_task_pending, 0, 12);
}

void build_task_result_view(lv_obj_t *scr)
{
    s_view_task_result = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_task_result, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_view_task_result, on_return_idle, LV_EVENT_CLICKED, nullptr);

    s_img_result = create_bunny_image(s_view_task_result, &s_bunny_large[BUNNY_STATE_CELEBRATE][0], -56);

    s_res_title = lv_label_create(s_view_task_result);
    lv_label_set_text(s_res_title, "Giỏi quá bé ơi!");
    lv_obj_set_width(s_res_title, 260);
    lv_label_set_long_mode(s_res_title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_res_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_res_title, &f20, 0);
    lv_obj_set_style_text_color(s_res_title, C_GOLD, 0);
    lv_obj_align(s_res_title, LV_ALIGN_CENTER, 0, 26);

    s_res_badge = lv_obj_create(s_view_task_result);
    lv_obj_set_size(s_res_badge, 152, 34);
    lv_obj_set_style_radius(s_res_badge, 17, 0);
    lv_obj_set_style_bg_color(s_res_badge, C_MINT, 0);
    lv_obj_set_style_bg_opa(s_res_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_res_badge, 0, 0);
    lv_obj_set_style_pad_all(s_res_badge, 0, 0);
    lv_obj_align(s_res_badge, LV_ALIGN_CENTER, 0, 64);
    lv_obj_clear_flag(s_res_badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(s_res_badge, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *ric = lv_image_create(s_res_badge);
    if (s_sprites_ready) lv_image_set_src(ric, &s_icons[BUNNY_ICON_CARROT]);
    lv_obj_align(ric, LV_ALIGN_LEFT_MID, 14, 0);

    s_res_badge_lbl = lv_label_create(s_res_badge);
    lv_label_set_text(s_res_badge_lbl, "+1 cà rốt!");
    lv_obj_set_style_text_font(s_res_badge_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_res_badge_lbl, C_BG, 0);
    lv_obj_align(s_res_badge_lbl, LV_ALIGN_LEFT_MID, 44, 0);

    s_res_sub = lv_label_create(s_view_task_result);
    lv_label_set_text(s_res_sub, "");
    lv_obj_set_width(s_res_sub, 250);
    lv_label_set_long_mode(s_res_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_res_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_res_sub, &f16, 0);
    lv_obj_set_style_text_color(s_res_sub, C_CREAM, 0);
    lv_obj_align(s_res_sub, LV_ALIGN_CENTER, 0, 102);
}

void build_no_carrots_view(lv_obj_t *scr)
{
    s_view_no_carrots = make_fullscreen_layer(scr);

    s_img_nocarrot = create_bunny_image(s_view_no_carrots, &s_bunny_large[BUNNY_STATE_ENCOURAGE][0], -64);

    s_nc_title = lv_label_create(s_view_no_carrots);
    lv_label_set_text(s_nc_title, "Hết cà rốt rồi!");
    lv_obj_set_width(s_nc_title, 250);
    lv_obj_set_style_text_align(s_nc_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_nc_title, &f20, 0);
    lv_obj_set_style_text_color(s_nc_title, C_CORAL, 0);
    lv_obj_align(s_nc_title, LV_ALIGN_CENTER, 0, 16);

    s_nc_sub = lv_label_create(s_view_no_carrots);
    lv_label_set_text(s_nc_sub, "Làm nhiệm vụ để có thêm nhé");
    lv_obj_set_width(s_nc_sub, 240);
    lv_label_set_long_mode(s_nc_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_nc_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_nc_sub, &f16, 0);
    lv_obj_set_style_text_color(s_nc_sub, C_CREAM, 0);
    lv_obj_align(s_nc_sub, LV_ALIGN_CENTER, 0, 46);

    lv_obj_t *sug_pill = lv_obj_create(s_view_no_carrots);
    lv_obj_set_size(sug_pill, 224, 32);
    lv_obj_set_style_radius(sug_pill, 14, 0);
    lv_obj_set_style_bg_color(sug_pill, C_CARD_SOFT, 0);
    lv_obj_set_style_border_width(sug_pill, 1, 0);
    lv_obj_set_style_border_color(sug_pill, C_PEACH, 0);
    lv_obj_set_style_pad_all(sug_pill, 4, 0);
    lv_obj_align(sug_pill, LV_ALIGN_CENTER, 0, 82);
    lv_obj_clear_flag(sug_pill, LV_OBJ_FLAG_SCROLLABLE);

    s_nc_suggest = lv_label_create(sug_pill);
    lv_label_set_text(s_nc_suggest, "Gợi ý: Đánh răng (+1)");
    lv_obj_set_style_text_font(s_nc_suggest, &f16, 0);
    lv_obj_set_style_text_color(s_nc_suggest, C_GOLD, 0);
    lv_obj_center(s_nc_suggest);

    lv_obj_t *home_btn = create_pill_btn(s_view_no_carrots, 136, 36, C_PEACH, "Về màn chính", C_BG);
    lv_obj_align(home_btn, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_add_event_cb(home_btn, on_return_idle, LV_EVENT_CLICKED, nullptr);

    build_page_dots(s_view_no_carrots, 0, 12);
}

void build_switch_confirm_modal(lv_obj_t *scr)
{
    s_switch_modal = lv_obj_create(scr);
    lv_obj_set_size(s_switch_modal, 270, 248);
    lv_obj_center(s_switch_modal);
    lv_obj_set_style_radius(s_switch_modal, 26, 0);
    lv_obj_set_style_bg_color(s_switch_modal, C_CARD, 0);
    lv_obj_set_style_bg_opa(s_switch_modal, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_switch_modal, 2, 0);
    lv_obj_set_style_border_color(s_switch_modal, C_PEACH, 0);
    lv_obj_set_style_pad_all(s_switch_modal, 14, 0);
    lv_obj_clear_flag(s_switch_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *hdr = lv_label_create(s_switch_modal);
    lv_label_set_text(hdr, "Đổi truyện khác?");
    lv_obj_set_style_text_font(hdr, &f20, 0);
    lv_obj_set_style_text_color(hdr, C_PEACH, 0);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 4);

    lv_obj_t *msg = lv_label_create(s_switch_modal);
    lv_label_set_text(msg, "Bé muốn đổi truyện khác à?\nSẽ tốn 1 củ cà rốt đó!");
    lv_obj_set_width(msg, 236);
    lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(msg, &f16, 0);
    lv_obj_set_style_text_color(msg, C_CREAM, 0);
    lv_obj_align(msg, LV_ALIGN_CENTER, 0, -14);

    s_switch_wallet_lbl = lv_label_create(s_switch_modal);
    lv_label_set_text(s_switch_wallet_lbl, "Ví hiện có: 5 cà rốt");
    lv_obj_set_style_text_font(s_switch_wallet_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_switch_wallet_lbl, C_MUTED, 0);
    lv_obj_align(s_switch_wallet_lbl, LV_ALIGN_CENTER, 0, 32);

    lv_obj_t *btn_yes = create_pill_btn(s_switch_modal, 112, 46, C_PEACH, "Đổi (-1)", C_BG);
    lv_obj_align(btn_yes, LV_ALIGN_BOTTOM_LEFT, 0, -4);
    lv_obj_add_event_cb(btn_yes, on_switch_yes, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_no = create_pill_btn(s_switch_modal, 116, 46, C_MINT, "Nghe tiếp", C_BG);
    lv_obj_align(btn_no, LV_ALIGN_BOTTOM_RIGHT, 0, -4);
    lv_obj_add_event_cb(btn_no, on_switch_no, LV_EVENT_CLICKED, nullptr);
}

/* Full-screen Parent View (reached by swiping left from Home/Idle, swipe right to go back) */
void build_parent_view(lv_obj_t *scr)
{
    s_view_parent = make_fullscreen_layer(scr);

    s_parent_hdr = lv_label_create(s_view_parent);
    lv_label_set_text(s_parent_hdr, "Phụ Huynh • Nhiệm Vụ");
    lv_obj_set_style_text_font(s_parent_hdr, &f20, 0);
    lv_obj_set_style_text_color(s_parent_hdr, C_PEACH, 0);
    lv_obj_align(s_parent_hdr, LV_ALIGN_TOP_MID, 0, 34);

    s_parent_hold_hint = lv_label_create(s_view_parent);
    lv_label_set_text(s_parent_hold_hint, "Giữ 1.5s để xác nhận • Quẹt phải quay lại");
    lv_obj_set_width(s_parent_hold_hint, 264);
    lv_obj_set_style_text_align(s_parent_hold_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_parent_hold_hint, &f16, 0);
    lv_obj_set_style_text_color(s_parent_hold_hint, C_MUTED, 0);
    lv_obj_align(s_parent_hold_hint, LV_ALIGN_TOP_MID, 0, 62);

    auto make_tab_body = [&](lv_obj_t *parent) {
        lv_obj_t *c = lv_obj_create(parent);
        lv_obj_remove_style_all(c);
        lv_obj_set_size(c, 276, 174);
        lv_obj_align(c, LV_ALIGN_CENTER, 0, 4);
        lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
        return c;
    };

    /* ---- Tab 0: Missions (Approve / Active / Start) ---- */
    s_ptab_missions = make_tab_body(s_view_parent);

    /* Sub-panel A: Approve pending task (Tốt & Chưa tốt require press-and-hold) */
    s_p_approve_box = lv_obj_create(s_ptab_missions);
    lv_obj_remove_style_all(s_p_approve_box);
    lv_obj_set_size(s_p_approve_box, 276, 174);
    lv_obj_add_flag(s_p_approve_box, LV_OBJ_FLAG_HIDDEN);

    s_p_approve_lbl = lv_label_create(s_p_approve_box);
    lv_label_set_text(s_p_approve_lbl, "Chờ duyệt:");
    lv_obj_set_width(s_p_approve_lbl, 260);
    lv_obj_set_style_text_align(s_p_approve_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_p_approve_lbl, &f20, 0);
    lv_obj_set_style_text_color(s_p_approve_lbl, C_CREAM, 0);
    lv_obj_align(s_p_approve_lbl, LV_ALIGN_TOP_MID, 0, 4);

    lv_obj_t *btn_good = create_pill_btn(s_p_approve_box, 126, 52, C_MINT, "Tốt (+1)", C_BG, &s_p_approve_good_lbl);
    lv_obj_align(btn_good, LV_ALIGN_CENTER, -68, 12);
    lv_obj_add_event_cb(btn_good, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_APPROVE_GOOD);

    lv_obj_t *btn_bad = create_pill_btn(s_p_approve_box, 126, 52, C_CORAL, "Chưa tốt", C_BG);
    lv_obj_align(btn_bad, LV_ALIGN_CENTER, 68, 12);
    lv_obj_add_event_cb(btn_bad, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_APPROVE_BAD);

    lv_obj_t *btn_skip = create_pill_btn(s_p_approve_box, 112, 34, C_CARD_SOFT, "Bỏ qua", C_MUTED);
    lv_obj_align(btn_skip, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_add_event_cb(btn_skip, on_parent_approve_cancel, LV_EVENT_CLICKED, nullptr);

    /* Sub-panel B: Running task controls */
    s_p_active_box = lv_obj_create(s_ptab_missions);
    lv_obj_remove_style_all(s_p_active_box);
    lv_obj_set_size(s_p_active_box, 276, 174);
    lv_obj_add_flag(s_p_active_box, LV_OBJ_FLAG_HIDDEN);

    s_p_active_lbl = lv_label_create(s_p_active_box);
    lv_label_set_text(s_p_active_lbl, "");
    lv_obj_set_width(s_p_active_lbl, 260);
    lv_obj_set_style_text_align(s_p_active_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_p_active_lbl, &f20, 0);
    lv_obj_set_style_text_color(s_p_active_lbl, C_CREAM, 0);
    lv_obj_align(s_p_active_lbl, LV_ALIGN_TOP_MID, 0, 12);

    lv_obj_t *btn_af = create_pill_btn(s_p_active_box, 126, 48, C_MINT, "Xong sớm", C_BG);
    lv_obj_align(btn_af, LV_ALIGN_BOTTOM_LEFT, 6, -16);
    lv_obj_add_event_cb(btn_af, on_parent_finish_active, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_ac = create_pill_btn(s_p_active_box, 126, 48, C_CORAL, "Hủy", C_BG);
    lv_obj_align(btn_ac, LV_ALIGN_BOTTOM_RIGHT, -6, -16);
    lv_obj_add_event_cb(btn_ac, on_parent_cancel_active, LV_EVENT_CLICKED, nullptr);

    /* Sub-panel C: 2x2 Task Launcher Grid */
    s_p_launch_box = lv_obj_create(s_ptab_missions);
    lv_obj_remove_style_all(s_p_launch_box);
    lv_obj_set_size(s_p_launch_box, 276, 174);

    lv_obj_t *l_hint = lv_label_create(s_p_launch_box);
    lv_label_set_text(l_hint, "Chạm để bắt đầu nhiệm vụ:");
    lv_obj_set_style_text_font(l_hint, &f16, 0);
    lv_obj_set_style_text_color(l_hint, C_MUTED, 0);
    lv_obj_align(l_hint, LV_ALIGN_TOP_MID, 0, 0);

    const int gx[4] = {-68, 68, -68, 68};
    const int gy[4] = {-18, -18, 48, 48};
    const lv_color_t gc[4] = {C_PEACH, C_SKY, C_MINT, C_LAVENDER};
    for (int i = 0; i < MAX_MISSION_TASKS; i++) {
        s_p_launch_btns[i] = create_pill_btn(s_p_launch_box, 128, 56, gc[i], "", C_BG, &s_p_launch_lbls[i]);
        lv_obj_set_style_radius(s_p_launch_btns[i], 16, 0);
        lv_obj_set_width(s_p_launch_lbls[i], 116);
        lv_label_set_long_mode(s_p_launch_lbls[i], LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(s_p_launch_lbls[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(s_p_launch_btns[i], LV_ALIGN_CENTER, gx[i], gy[i]);
        lv_obj_add_event_cb(s_p_launch_btns[i], on_parent_start_task, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    /* ---- Tab 1: Wallet (+/- require press-and-hold) ---- */
    s_ptab_wallet = make_tab_body(s_view_parent);
    lv_obj_add_flag(s_ptab_wallet, LV_OBJ_FLAG_HIDDEN);

    s_p_wallet_info = lv_label_create(s_ptab_wallet);
    lv_label_set_text(s_p_wallet_info, "");
    lv_obj_set_width(s_p_wallet_info, 264);
    lv_obj_set_style_text_align(s_p_wallet_info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_p_wallet_info, &f16, 0);
    lv_obj_set_style_text_color(s_p_wallet_info, C_CREAM, 0);
    lv_obj_align(s_p_wallet_info, LV_ALIGN_TOP_MID, 0, 10);

    lv_obj_t *btn_wp = create_pill_btn(s_ptab_wallet, 126, 52, C_MINT, "+1 Cà rốt", C_BG);
    lv_obj_align(btn_wp, LV_ALIGN_BOTTOM_LEFT, 6, -12);
    lv_obj_add_event_cb(btn_wp, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_WALLET_PLUS);

    lv_obj_t *btn_wm = create_pill_btn(s_ptab_wallet, 126, 52, C_CORAL, "-1 Cà rốt", C_BG);
    lv_obj_align(btn_wm, LV_ALIGN_BOTTOM_RIGHT, -6, -12);
    lv_obj_add_event_cb(btn_wm, on_sensitive_parent_btn, LV_EVENT_ALL, (void *)(intptr_t)HOLD_WALLET_MINUS);

    /* ---- Tab 2: System & OTA ---- */
    s_ptab_system = make_tab_body(s_view_parent);
    lv_obj_add_flag(s_ptab_system, LV_OBJ_FLAG_HIDDEN);

    s_parent_info = lv_label_create(s_ptab_system);
    lv_label_set_text(s_parent_info, "");
    lv_obj_set_width(s_parent_info, 260);
    lv_label_set_long_mode(s_parent_info, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_parent_info, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_parent_info, &f16, 0);
    lv_obj_set_style_text_color(s_parent_info, C_CREAM, 0);
    lv_obj_align(s_parent_info, LV_ALIGN_TOP_MID, 0, 6);

    lv_obj_t *btn_ota = create_pill_btn(s_ptab_system, 168, 42, C_PEACH, "Kiểm tra OTA", C_BG);
    lv_obj_align(btn_ota, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_add_event_cb(btn_ota, on_parent_check_ota, LV_EVENT_CLICKED, nullptr);

    /* ---- Bottom 3 Tab Buttons + Page Dots (page 1 active) ---- */
    const char *tab_names[3] = {"Việc", "Ví", "Máy"};
    const int tab_x[3] = {-74, 0, 74};
    for (int i = 0; i < 3; i++) {
        s_pbtn_tab[i] = create_pill_btn(s_view_parent, 66, 36, C_CARD_SOFT, tab_names[i], C_CREAM);
        lv_obj_set_style_radius(s_pbtn_tab[i], 14, 0);
        lv_obj_align(s_pbtn_tab[i], LV_ALIGN_BOTTOM_MID, tab_x[i], -34);
        lv_obj_add_event_cb(s_pbtn_tab[i], on_parent_tab_click, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    }

    build_page_dots(s_view_parent, 1, 12);
    select_parent_tab(0);
}

void update_bunny_animation(const app_state_snapshot_t &snap, day_slot_t slot)
{
    if (!s_sprites_ready) return;
    const day_slot_info_t *sinfo = time_of_day_slot_info(slot);
    bool sleeping_anim = (snap.mode == APP_MODE_SLEEP && sinfo->is_sleeping_anim);
    bool paused = (snap.mode == APP_MODE_PLAYING && snap.play_paused);
    int speed_div = sleeping_anim ? 6 : 4;
    int frame = paused ? 0 : ((s_anim_tick / speed_div) % BUNNY_FRAMES_PER_STATE);

    bunny_state_t target_state = BUNNY_STATE_IDLE;
    switch (snap.mode) {
    case APP_MODE_IDLE:         target_state = sinfo->idle_bunny_state; break;
    case APP_MODE_LISTENING:    target_state = BUNNY_STATE_LISTENING; break;
    case APP_MODE_THINKING:     target_state = BUNNY_STATE_THINKING; break;
    case APP_MODE_PLAYING:      target_state = BUNNY_STATE_PLAYING; break;
    case APP_MODE_REJECT:       target_state = BUNNY_STATE_REJECT; break;
    case APP_MODE_SLEEP:        target_state = sinfo->sleep_bunny_state; break;
    case APP_MODE_TASK_ACTIVE:  target_state = task_icon_to_bunny(snap.active_run.icon); break;
    case APP_MODE_TASK_PENDING: target_state = BUNNY_STATE_THINKING; break;
    case APP_MODE_TASK_RESULT:  target_state = snap.result_view.is_good ? BUNNY_STATE_CELEBRATE : BUNNY_STATE_ENCOURAGE; break;
    case APP_MODE_NO_CARROTS:   target_state = BUNNY_STATE_ENCOURAGE; break;
    default:                    return;
    }

    if (frame == s_last_sprite_frame && (int)target_state == s_last_bunny_state && snap.mode == s_last_mode) {
        return;
    }
    s_last_sprite_frame = frame;
    s_last_bunny_state = (int)target_state;

    switch (snap.mode) {
    case APP_MODE_IDLE:         lv_image_set_src(s_img_idle, &s_bunny_large[target_state][frame]); break;
    case APP_MODE_LISTENING:    lv_image_set_src(s_img_listen, &s_bunny_large[target_state][frame]); break;
    case APP_MODE_THINKING:     lv_image_set_src(s_img_think, &s_bunny_large[target_state][frame]); break;
    case APP_MODE_PLAYING:      lv_image_set_src(s_img_play, &s_bunny_play[frame]); break;
    case APP_MODE_REJECT:       lv_image_set_src(s_img_reject, &s_bunny_large[target_state][frame]); break;
    case APP_MODE_SLEEP:        lv_image_set_src(s_img_sleep, &s_bunny_large[target_state][frame]); break;
    case APP_MODE_TASK_ACTIVE:  lv_image_set_src(s_img_task, &s_bunny_large[target_state][frame]); break;
    case APP_MODE_TASK_PENDING: lv_image_set_src(s_img_pending, &s_bunny_large[target_state][frame]); break;
    case APP_MODE_TASK_RESULT:  lv_image_set_src(s_img_result, &s_bunny_large[target_state][frame]); break;
    case APP_MODE_NO_CARROTS:   lv_image_set_src(s_img_nocarrot, &s_bunny_large[target_state][frame]); break;
    default: break;
    }
}

void update_wallet_pills(const wallet_state_t &w)
{
    int spc = w.stars_per_carrot > 0 ? w.stars_per_carrot : 5;
    if (w.carrots == s_last_wallet_c && w.stars == s_last_wallet_s && spc == s_last_wallet_spc) {
        return;
    }
    s_last_wallet_c = w.carrots;
    s_last_wallet_s = w.stars;
    s_last_wallet_spc = spc;

    char cbuf[16];
    char sbuf[16];
    snprintf(cbuf, sizeof(cbuf), "%d", w.carrots);
    snprintf(sbuf, sizeof(sbuf), "%d/%d", w.stars, spc);
    lv_label_set_text(s_idle_wallet_carrots, cbuf);
    lv_label_set_text(s_idle_wallet_stars, sbuf);
    lv_label_set_text(s_sleep_wallet_carrots, cbuf);
    lv_label_set_text(s_sleep_wallet_stars, sbuf);
}

/* Fast 30ms LVGL timer for smooth horizontal swipe detection and 1.5s hold filling ring */
void gesture_hold_tick_cb(lv_timer_t *)
{
    int64_t now = esp_timer_get_time();

    /* 1. Pointer swipe detector (works over any child widget without blocking taps) */
    lv_indev_t *indev = lv_indev_get_next(nullptr);
    while (indev && lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER) {
        indev = lv_indev_get_next(indev);
    }
    if (indev) {
        lv_indev_state_t st = lv_indev_get_state(indev);
        lv_point_t pt = {};
        lv_indev_get_point(indev, &pt);

        if (st == LV_INDEV_STATE_PRESSED) {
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

                if (adx >= kSwipeSuppressDx && adx > ady) {
                    s_swipe_suppress_until_us = now + kSwipeSuppressUs;
                    if (s_hold_action != HOLD_NONE) {
                        cancel_parent_hold();
                    }
                }

                if (adx >= kSwipeMinDx && adx * 10 > ady * 13) {
                    s_swipe_handled = true;
                    s_swipe_suppress_until_us = now + kSwipeSuppressUs;
                    wake_brightness();
                    app_mode_t cur = app_state_get_mode();
                    if (dx < 0) {
                        /* Swipe LEFT -> open Parent screen */
                        if (cur == APP_MODE_IDLE || cur == APP_MODE_SLEEP ||
                            cur == APP_MODE_TASK_PENDING || cur == APP_MODE_TASK_ACTIVE ||
                            cur == APP_MODE_NO_CARROTS || cur == APP_MODE_REJECT) {
                            open_parent_screen(cur);
                        }
                    } else {
                        /* Swipe RIGHT -> return from Parent screen */
                        if (cur == APP_MODE_PARENT_HOME) {
                            close_parent_screen();
                        }
                    }
                }
            }
        } else {
            s_touch_down = false;
            s_swipe_handled = false;
        }
    }

    /* 2. Press-and-hold filling confirmation ring on Parent screen */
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

void ui_tick_cb(lv_timer_t *)
{
    static app_state_snapshot_t snap;
    app_state_get(&snap);
    int64_t now = esp_timer_get_time();
    s_anim_tick++;

    int loc_h = -1, loc_m = -1;
    day_slot_t slot = time_of_day_current_slot(&snap.cfg.day_slots, &loc_h, &loc_m);
    const day_slot_info_t *sinfo = time_of_day_slot_info(slot);

    /* Story-switch confirmation overlay */
    if (snap.mode == APP_MODE_PLAYING && snap.story_turn.switch_confirm_open) {
        if (lv_obj_has_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN)) {
            char wbuf[48];
            snprintf(wbuf, sizeof(wbuf), "Ví hiện có: %d cà rốt", snap.wallet.carrots);
            lv_label_set_text(s_switch_wallet_lbl, wbuf);
            lv_obj_clear_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(s_switch_modal);
        }
    } else if (!lv_obj_has_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_add_flag(s_switch_modal, LV_OBJ_FLAG_HIDDEN);
    }

    /* Connectivity indicator dot at top */
    lv_color_t dot_c = snap.backend_ok ? C_MINT : (snap.wifi_connected ? C_PEACH : C_CORAL);
    lv_obj_set_style_bg_color(s_status_dot, dot_c, 0);

    update_wallet_pills(snap.wallet);

    /* Temporary notice pill */
    if (snap.notice_text[0] && now < snap.notice_until_us) {
        lv_label_set_text(s_notice_lbl, snap.notice_text);
        lv_obj_clear_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(s_notice_pill);
    } else {
        lv_obj_add_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);
    }

    /* Switch screens on mode change */
    if (snap.mode != s_last_mode) {
        s_last_mode = snap.mode;
        s_last_sprite_frame = -1;
        s_last_bunny_state = -1;
        s_last_sleep_slot = (day_slot_t)-1;
        s_last_idle_slot = (day_slot_t)-1;
        s_last_clock_hm = -2;
        if (snap.mode != APP_MODE_PARENT_HOME) {
            cancel_parent_hold();
        }
        switch (snap.mode) {
        case APP_MODE_IDLE:         show_only_view(s_view_idle); break;
        case APP_MODE_LISTENING:    show_only_view(s_view_listen); break;
        case APP_MODE_THINKING:     show_only_view(s_view_think); break;
        case APP_MODE_PLAYING:      show_only_view(s_view_play); break;
        case APP_MODE_REJECT:       show_only_view(s_view_reject); break;
        case APP_MODE_SLEEP:        show_only_view(s_view_sleep); break;
        case APP_MODE_OTA:          show_only_view(s_view_ota); break;
        case APP_MODE_TASK_ACTIVE:  show_only_view(s_view_task_active); break;
        case APP_MODE_TASK_PENDING: show_only_view(s_view_task_pending); break;
        case APP_MODE_TASK_RESULT:  show_only_view(s_view_task_result); break;
        case APP_MODE_NO_CARROTS:   show_only_view(s_view_no_carrots); break;
        case APP_MODE_PARENT_HOME:
            show_only_view(s_view_parent);
            refresh_parent_screen_content(snap);
            break;
        }
    }

    update_bunny_animation(snap, slot);

    /* Mode-specific ring animation, labels, backdrop, and backlight dimming */
    if (snap.mode == APP_MODE_IDLE) {
        apply_brightness(kBrightNormal);
        apply_screen_bg(sinfo->bg_hex);
        lv_arc_set_bg_angles(s_ring_arc, 0, 360);
        lv_arc_set_angles(s_ring_arc, 0, 0);
        if (slot != s_last_idle_slot || snap.backend_ok != s_last_idle_backend_ok ||
            snap.wifi_connected != s_last_idle_wifi_ok) {
            s_last_idle_slot = slot;
            s_last_idle_backend_ok = snap.backend_ok;
            s_last_idle_wifi_ok = snap.wifi_connected;
            const char *idle_head = (snap.backend_ok && slot != DAY_SLOT_NIGHT)
                                        ? sinfo->headline
                                        : "Bé Thỏ Kể Chuyện";
            const char *idle_sub = snap.backend_ok
                                       ? sinfo->idle_subtitle
                                       : (snap.wifi_connected ? "Đang tìm máy chủ truyện..."
                                                              : "Đang kết nối Wi-Fi...");
            lv_label_set_text(s_idle_title, idle_head);
            lv_label_set_text(s_idle_sub, idle_sub);
        }
    } else if (snap.mode == APP_MODE_LISTENING) {
        apply_brightness(kBrightNormal);
        apply_screen_bg(0x1A1D3A);
        int sweep = 28 + (int)snap.mic_level * 332 / 100;
        int start = (270 - sweep / 2 + 360) % 360;
        static const lv_color_t kWaveColors[4] = {C_MINT, C_SKY, C_LAVENDER, C_PINK};
        lv_obj_set_style_arc_color(s_ring_arc, kWaveColors[(s_anim_tick / 5) % 4], LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, start, (start + sweep) % 360);
        int pulse_sz = 136 + (int)snap.mic_level * 56 / 100;
        lv_obj_set_size(s_listen_pulse, pulse_sz, pulse_sz);
    } else if (snap.mode == APP_MODE_THINKING) {
        apply_brightness(kBrightNormal);
        apply_screen_bg(0x1A1D3A);
        int ang = (s_anim_tick * 14) % 360;
        lv_obj_set_style_arc_color(s_ring_arc, C_LAVENDER, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, ang, (ang + 115) % 360);
        static const char *kDots[4] = {
            "Thỏ đang tìm chuyện",
            "Thỏ đang tìm chuyện.",
            "Thỏ đang tìm chuyện..",
            "Thỏ đang tìm chuyện...",
        };
        lv_label_set_text(s_think_lbl, kDots[(s_anim_tick / 5) % 4]);
    } else if (snap.mode == APP_MODE_PLAYING) {
        bool dim = !snap.play_paused && !snap.story_turn.switch_confirm_open &&
                   (now - snap.last_touch_us) >= kAutoDimAfterUs &&
                   (now - snap.play_started_us) >= kAutoDimAfterUs;
        apply_brightness(dim ? kBrightDimPlay : kBrightNormal);
        apply_screen_bg(0x1A1D3A);

        lv_obj_set_style_arc_color(s_ring_arc, C_PEACH, LV_PART_INDICATOR);
        int sweep = (int)snap.play_progress_pct * 360 / 100;
        lv_arc_set_angles(s_ring_arc, 270, (270 + (sweep > 0 ? sweep : 4)) % 360);
        lv_label_set_text(s_play_title, snap.story_title[0] ? snap.story_title : "Truyện cổ tích");

        int free_sec = snap.cfg.preview_free_sec > 0 ? snap.cfg.preview_free_sec : 30;
        int elap_s = (int)(snap.story_turn.elapsed_play_ms / 1000LL);
        if (snap.play_paused) {
            lv_label_set_text(s_play_status, "Đang tạm dừng");
        } else if (elap_s < free_sec && snap.story_turn.previews_used < snap.cfg.max_previews_per_turn) {
            char pbuf[40];
            snprintf(pbuf, sizeof(pbuf), "Nghe thử (%ds)", free_sec - elap_s);
            lv_label_set_text(s_play_status, pbuf);
        } else {
            lv_label_set_text(s_play_status, "Đang kể chuyện");
        }
        lv_label_set_text(s_play_pause_ico, snap.play_paused ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE);
        lv_label_set_text(s_play_pause_cap, snap.play_paused ? "Phát" : "Dừng");
    } else if (snap.mode == APP_MODE_REJECT) {
        apply_brightness(kBrightNormal);
        apply_screen_bg(0x1A1D3A);
        lv_obj_set_style_arc_color(s_ring_arc, C_CORAL, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, 0, 360);
        lv_label_set_text(s_reject_lbl,
                          snap.reply_text[0] ? snap.reply_text : "Thỏ chỉ kể chuyện cổ tích thôi nè!");
    } else if (snap.mode == APP_MODE_SLEEP) {
        apply_brightness(sinfo->sleep_brightness);
        apply_screen_bg(sinfo->bg_hex);
        if (slot != s_last_sleep_slot) {
            s_last_sleep_slot = slot;
            lv_obj_set_style_arc_color(s_ring_arc, lv_color_hex(sinfo->ring_hex), LV_PART_INDICATOR);
            lv_arc_set_angles(s_ring_arc, 0, 360);
            lv_label_set_text(s_sleep_title, sinfo->headline);
            lv_label_set_text(s_sleep_sub, sinfo->sleep_subtitle);
        }
        int hm = (loc_h >= 0 && loc_m >= 0) ? (loc_h * 60 + loc_m) : -1;
        if (hm != s_last_clock_hm) {
            s_last_clock_hm = hm;
            if (hm >= 0) {
                char clk[12];
                snprintf(clk, sizeof(clk), "%02d:%02d", loc_h, loc_m);
                lv_label_set_text(s_sleep_clock, clk);
                lv_obj_clear_flag(s_sleep_clock, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_sleep_clock, LV_OBJ_FLAG_HIDDEN);
            }
        }
    } else if (snap.mode == APP_MODE_OTA) {
        apply_brightness(kBrightNormal);
        apply_screen_bg(0x1A1D3A);
        lv_obj_set_style_arc_color(s_ring_arc, C_SKY, LV_PART_INDICATOR);
        int sweep = (int)snap.ota_progress_pct * 360 / 100;
        lv_arc_set_angles(s_ring_arc, 270, (270 + (sweep > 0 ? sweep : 4)) % 360);
        char pct_buf[16];
        snprintf(pct_buf, sizeof(pct_buf), "%u%%", (unsigned)snap.ota_progress_pct);
        lv_label_set_text(s_ota_pct_lbl, pct_buf);
        char ver_buf[96];
        snprintf(ver_buf, sizeof(ver_buf), "Đang tải bản v%s...",
                 snap.ota_target_ver[0] ? snap.ota_target_ver : "mới");
        lv_label_set_text(s_ota_ver_lbl, ver_buf);
    } else if (snap.mode == APP_MODE_TASK_ACTIVE) {
        apply_brightness(kBrightNormal);
        int dur = snap.active_run.duration_sec > 0 ? snap.active_run.duration_sec : 60;
        int rem = snap.active_run.remaining_sec;
        if (rem < 0) rem = 0;
        if (rem > dur) rem = dur;
        bool warn5 = (dur > 300 && rem <= 300);

        apply_screen_bg(warn5 ? 0x282242 : 0x1C2444);
        lv_obj_set_style_arc_color(s_ring_arc, warn5 ? C_PEACH : C_MINT, LV_PART_INDICATOR);
        int sweep = (rem * 360) / dur;
        if (sweep < 6 && rem > 0) sweep = 6;
        lv_arc_set_angles(s_ring_arc, 270, (270 + sweep) % 360);

        lv_label_set_text(s_task_title, snap.active_run.task_name[0] ? snap.active_run.task_name : "Nhiệm vụ");
        char tbuf[16];
        snprintf(tbuf, sizeof(tbuf), "%02d:%02d", rem / 60, rem % 60);
        lv_label_set_text(s_task_timer, tbuf);
        lv_obj_set_style_text_color(s_task_timer, warn5 ? C_GOLD : C_CREAM, 0);
        lv_label_set_text(s_task_sub, warn5 ? "Còn dưới 5 phút nữa nha bé!" : "Bé Thỏ làm cùng bé nha!");
    } else if (snap.mode == APP_MODE_TASK_PENDING) {
        apply_brightness(kBrightNormal);
        apply_screen_bg(0x201E42);
        lv_obj_set_style_arc_color(s_ring_arc, (s_anim_tick / 8) % 2 ? C_LAVENDER : C_PEACH, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, 0, 360);
        lv_label_set_text(s_pend_task_lbl,
                          snap.pending_run.task_name[0] ? snap.pending_run.task_name : "Nhiệm vụ của bé");
    } else if (snap.mode == APP_MODE_TASK_RESULT) {
        apply_brightness(kBrightNormal);
        bool good = snap.result_view.is_good;
        apply_screen_bg(good ? 0x241E4A : 0x221C3C);
        lv_obj_set_style_arc_color(s_ring_arc, good ? C_GOLD : C_PINK, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, 0, 360);

        if (good) {
            if (snap.result_view.is_star_bonus) {
                lv_label_set_text(s_res_title, "Đủ sao rồi bé ơi!");
            } else if (snap.result_view.streak_bonus > 0) {
                lv_label_set_text(s_res_title, "Chuỗi ngày tuyệt vời!");
            } else {
                lv_label_set_text(s_res_title, "Giỏi quá bé ơi!");
            }
            lv_obj_set_style_text_color(s_res_title, C_GOLD, 0);
            lv_obj_clear_flag(s_res_badge, LV_OBJ_FLAG_HIDDEN);
            char bbuf[32];
            snprintf(bbuf, sizeof(bbuf), "+%d cà rốt!", snap.result_view.carrots_delta > 0 ? snap.result_view.carrots_delta : 1);
            lv_label_set_text(s_res_badge_lbl, bbuf);
            char sbuf[72];
            snprintf(sbuf, sizeof(sbuf), "Ví hiện có: %d cà rốt", snap.wallet.carrots);
            lv_label_set_text(s_res_sub, sbuf);
        } else {
            lv_label_set_text(s_res_title, "Lần sau mình cố nhé!");
            lv_obj_set_style_text_color(s_res_title, C_CREAM, 0);
            lv_obj_add_flag(s_res_badge, LV_OBJ_FLAG_HIDDEN);
            char sbuf[96];
            if (snap.result_view.carrots_delta < 0) {
                snprintf(sbuf, sizeof(sbuf), "%d cà rốt • Ví còn %d cà rốt",
                         snap.result_view.carrots_delta, snap.wallet.carrots);
            } else {
                snprintf(sbuf, sizeof(sbuf), "Bé Thỏ luôn cổ vũ bé!");
            }
            lv_label_set_text(s_res_sub, sbuf);
        }
    } else if (snap.mode == APP_MODE_NO_CARROTS) {
        apply_brightness(kBrightNormal);
        apply_screen_bg(0x261C3A);
        lv_obj_set_style_arc_color(s_ring_arc, C_CORAL, LV_PART_INDICATOR);
        lv_arc_set_angles(s_ring_arc, 0, 360);

        bool is_cap = (strcmp(snap.wallet.blocked_reason, "daily_cap") == 0);
        if (is_cap) {
            lv_label_set_text(s_nc_title, "Hôm nay nghe đủ rồi!");
            char sbuf[72];
            snprintf(sbuf, sizeof(sbuf), "Đã nghe %d/%d lượt. Mai nghe tiếp nhé!",
                     snap.wallet.turns_used_today, snap.wallet.daily_listening_cap);
            lv_label_set_text(s_nc_sub, sbuf);
            lv_label_set_text(s_nc_suggest, "Nghỉ ngơi giữ mắt khỏe nhé!");
        } else {
            lv_label_set_text(s_nc_title, "Hết cà rốt rồi!");
            lv_label_set_text(s_nc_sub, "Làm nhiệm vụ để có thêm nhé");
            char sug[80];
            snprintf(sug, sizeof(sug), "Gợi ý: %s (+%d)",
                     snap.wallet.suggested_task_name[0] ? snap.wallet.suggested_task_name : "Đánh răng",
                     snap.wallet.suggested_task_reward > 0 ? snap.wallet.suggested_task_reward : 1);
            lv_label_set_text(s_nc_suggest, sug);
        }
    } else if (snap.mode == APP_MODE_PARENT_HOME) {
        apply_brightness(kBrightNormal);
        apply_screen_bg(0x1D2144);
        if (s_hold_action == HOLD_NONE) {
            lv_obj_set_style_arc_width(s_ring_arc, 8, LV_PART_INDICATOR);
            lv_obj_set_style_arc_color(s_ring_arc, C_LAVENDER, LV_PART_INDICATOR);
            lv_arc_set_angles(s_ring_arc, 0, 0);
        }
        if (s_anim_tick % 5 == 0) {
            refresh_parent_screen_content(snap);
        }
    }
}

} // namespace

void ui_init(void)
{
    init_bunny_sprites();

    f16 = font_vn_16;
    f16.fallback = &lv_font_montserrat_16;
    f20 = font_vn_20;
    f20.fallback = &lv_font_montserrat_20;

    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, C_BG, 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* 360-degree outer progress / countdown / hold-confirm / waveform arc */
    s_ring_arc = lv_arc_create(scr);
    lv_obj_set_size(s_ring_arc, 348, 348);
    lv_obj_center(s_ring_arc);
    lv_arc_set_rotation(s_ring_arc, 0);
    lv_arc_set_bg_angles(s_ring_arc, 0, 360);
    lv_arc_set_angles(s_ring_arc, 0, 0);
    lv_obj_remove_style(s_ring_arc, nullptr, LV_PART_KNOB);
    lv_obj_clear_flag(s_ring_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(s_ring_arc, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_width(s_ring_arc, 8, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(s_ring_arc, C_CARD, LV_PART_MAIN);
    lv_obj_set_style_arc_color(s_ring_arc, C_PEACH, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(s_ring_arc, true, LV_PART_INDICATOR);

    /* Subtle connectivity dot at top */
    s_status_dot = lv_obj_create(scr);
    lv_obj_remove_style_all(s_status_dot);
    lv_obj_set_size(s_status_dot, 10, 10);
    lv_obj_set_style_radius(s_status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(s_status_dot, C_CORAL, 0);
    lv_obj_set_style_bg_opa(s_status_dot, LV_OPA_COVER, 0);
    lv_obj_align(s_status_dot, LV_ALIGN_TOP_MID, 0, 14);

    build_idle_view(scr);
    build_listen_view(scr);
    build_think_view(scr);
    build_play_view(scr);
    build_reject_view(scr);
    build_sleep_view(scr);
    build_ota_view(scr);
    build_task_active_view(scr);
    build_task_pending_view(scr);
    build_task_result_view(scr);
    build_no_carrots_view(scr);
    build_parent_view(scr);
    build_switch_confirm_modal(scr);

    /* Floating notice pill */
    s_notice_pill = lv_obj_create(scr);
    lv_obj_set_style_radius(s_notice_pill, 16, 0);
    lv_obj_set_style_bg_color(s_notice_pill, C_CARD_SOFT, 0);
    lv_obj_set_style_bg_opa(s_notice_pill, LV_OPA_90, 0);
    lv_obj_set_style_border_width(s_notice_pill, 1, 0);
    lv_obj_set_style_border_color(s_notice_pill, C_PEACH, 0);
    lv_obj_set_style_pad_hor(s_notice_pill, 14, 0);
    lv_obj_set_style_pad_ver(s_notice_pill, 6, 0);
    lv_obj_set_size(s_notice_pill, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(s_notice_pill, LV_ALIGN_TOP_MID, 0, 62);
    lv_obj_add_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);

    s_notice_lbl = lv_label_create(s_notice_pill);
    lv_label_set_text(s_notice_lbl, "");
    lv_obj_set_style_text_font(s_notice_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_notice_lbl, C_CREAM, 0);

    show_only_view(s_view_idle);
    apply_brightness(kBrightNormal);
    lv_timer_create(ui_tick_cb, 80, nullptr);
    lv_timer_create(gesture_hold_tick_cb, 30, nullptr);
}
