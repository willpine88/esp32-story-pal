/* SPDX-License-Identifier: Apache-2.0
 * Round 360x360 LVGL 9 UI with animated Bé Thỏ Pixel Art sprites & time-of-day scenes (v0.3.0). */
#include "ui.h"

#include <stdio.h>
#include <string.h>
#include "app_state.h"
#include "assets/bunny_sprites.h"
#include "audio_player.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lvgl.h"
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
constexpr int64_t kParentHoldUs = 3LL * 1000000LL;

constexpr int kBunnyScaleLarge = 4;  /* 36 * 4 = 144x144 */
constexpr int kBunnyScalePlay = 3;   /* 36 * 3 = 108x108 */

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
const lv_color_t C_CREAM = lv_color_hex(0xFFF7ED);
const lv_color_t C_MUTED = lv_color_hex(0xA5B4FC);

lv_font_t f16;
lv_font_t f20;

/* PSRAM-backed animated Bé Thỏ pixel sprites */
lv_image_dsc_t s_bunny_large[BUNNY_STATE_COUNT][BUNNY_FRAMES_PER_STATE];
lv_image_dsc_t s_bunny_play[BUNNY_FRAMES_PER_STATE];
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

/* Dynamic widgets */
lv_obj_t *s_img_idle = nullptr;
lv_obj_t *s_img_listen = nullptr;
lv_obj_t *s_img_think = nullptr;
lv_obj_t *s_img_play = nullptr;
lv_obj_t *s_img_reject = nullptr;
lv_obj_t *s_img_sleep = nullptr;

lv_obj_t *s_idle_title = nullptr;
lv_obj_t *s_idle_sub = nullptr;
lv_obj_t *s_sleep_clock = nullptr;
lv_obj_t *s_sleep_title = nullptr;
lv_obj_t *s_sleep_sub = nullptr;
lv_obj_t *s_listen_pulse = nullptr;
lv_obj_t *s_think_lbl = nullptr;
lv_obj_t *s_play_title = nullptr;
lv_obj_t *s_play_status = nullptr;
lv_obj_t *s_play_pause_ico = nullptr;
lv_obj_t *s_play_pause_cap = nullptr;
lv_obj_t *s_reject_lbl = nullptr;
lv_obj_t *s_ota_pct_lbl = nullptr;
lv_obj_t *s_ota_ver_lbl = nullptr;

/* Hidden parent menu overlay */
lv_obj_t *s_parent_zone = nullptr;
lv_obj_t *s_parent_modal = nullptr;
lv_obj_t *s_parent_info = nullptr;
bool s_parent_pressing = false;
int64_t s_parent_press_us = 0;

app_mode_t s_last_mode = (app_mode_t)-1;
day_slot_t s_last_sleep_slot = (day_slot_t)-1;
day_slot_t s_last_idle_slot = (day_slot_t)-1;
bool s_last_idle_backend_ok = false;
bool s_last_idle_wifi_ok = false;
int s_last_clock_hm = -2;
uint32_t s_last_bg_hex = 0x1A1D3A;
int s_last_brightness = -1;
int s_anim_tick = 0;
int s_last_sprite_frame = -1;
int s_last_bunny_state = -1;

bool expand_sprite_frame(const uint8_t *src_px, int scale, lv_image_dsc_t *dst)
{
    int w = BUNNY_SRC_SIZE * scale;
    size_t n = (size_t)w * (size_t)w;
    size_t bytes = n * 3; /* RGB565A8: w*h*2 RGB565 + w*h alpha */
    auto *buf = (uint8_t *)heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return false;

    auto *rgb = (uint16_t *)buf;
    uint8_t *alpha = buf + n * 2;
    for (int y = 0; y < w; y++) {
        const uint8_t *row = src_px + (y / scale) * BUNNY_SRC_SIZE;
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
            if (!expand_sprite_frame(kBunnyFrames[st][f], kBunnyScaleLarge, &s_bunny_large[st][f])) {
                ESP_LOGE(TAG, "PSRAM OOM expanding bunny state=%d frame=%d", st, f);
                return;
            }
            total_bytes += s_bunny_large[st][f].data_size;
        }
    }
    for (int f = 0; f < BUNNY_FRAMES_PER_STATE; f++) {
        if (!expand_sprite_frame(kBunnyFrames[BUNNY_STATE_PLAYING][f], kBunnyScalePlay, &s_bunny_play[f])) {
            ESP_LOGE(TAG, "PSRAM OOM expanding compact playing bunny frame=%d", f);
            return;
        }
        total_bytes += s_bunny_play[f].data_size;
    }
    s_sprites_ready = true;
    ESP_LOGI(TAG, "Bé Thỏ pixel sprites ready in PSRAM (%u KB, free PSRAM=%u KB)",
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
    lv_obj_set_style_shadow_width(btn, 16, 0);
    lv_obj_set_style_shadow_color(btn, bg, 0);
    lv_obj_set_style_shadow_opa(btn, LV_OPA_30, 0);

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, symbol);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, fg, 0);
    lv_obj_center(lbl);
    return btn;
}

void on_tap_to_talk(lv_event_t *)
{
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
    voice_vad_trigger_next_story();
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
    wake_brightness();
    app_state_set_mode(APP_MODE_IDLE);
}

void on_parent_zone_event(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    if (code == LV_EVENT_PRESSED) {
        wake_brightness();
        s_parent_pressing = true;
        s_parent_press_us = esp_timer_get_time();
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        s_parent_pressing = false;
    }
}

void on_parent_check_ota(lv_event_t *)
{
    wake_brightness();
    lv_obj_add_flag(s_parent_modal, LV_OBJ_FLAG_HIDDEN);
    app_state_set_notice("Đang kiểm tra bản cập nhật...", 2500);
    ota_updater_check_now();
}

void on_parent_close(lv_event_t *)
{
    wake_brightness();
    lv_obj_add_flag(s_parent_modal, LV_OBJ_FLAG_HIDDEN);
}

void open_parent_modal(const app_state_snapshot_t &snap)
{
    int loc_h = -1, loc_m = -1;
    day_slot_t slot = time_of_day_current_slot(&snap.cfg.day_slots, &loc_h, &loc_m);
    const day_slot_info_t *sinfo = time_of_day_slot_info(slot);
    char time_line[48];
    if (loc_h >= 0 && loc_m >= 0) {
        snprintf(time_line, sizeof(time_line), "%02d:%02d (%s)", loc_h, loc_m, sinfo->vn_label);
    } else {
        snprintf(time_line, sizeof(time_line), "Chưa đồng bộ");
    }

    char buf[384];
    snprintf(buf, sizeof(buf),
             "Phiên bản: v%s (%s)\n"
             "Giờ: %s\n"
             "IP thiết bị: %s\n"
             "Wi-Fi: %s (%d dBm)\n"
             "Âm lượng: %d%% (tối đa %d%%)\n"
             "Máy chủ: %s:%d\n"
             "Trạng thái: %s",
             STORY_PAL_APP_VERSION,
             snap.ota_valid_marked ? "OTA OK" : "Chờ xác nhận",
             time_line,
             snap.wifi_connected ? snap.ip_str : "Chưa có IP",
             snap.wifi_connected ? "Đã kết nối" : "Đang kết nối",
             snap.rssi,
             snap.current_volume,
             snap.cfg.max_volume,
             snap.backend_host[0] ? snap.backend_host : CONFIG_STORY_PAL_SERVER_HOST,
             CONFIG_STORY_PAL_SERVER_PORT,
             snap.backend_ok ? "Sẵn sàng" : "Chưa kết nối");
    lv_label_set_text(s_parent_info, buf);
    lv_obj_clear_flag(s_parent_modal, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_parent_modal);
}

void show_only_view(lv_obj_t *active)
{
    lv_obj_t *views[] = {
        s_view_idle, s_view_listen, s_view_think,
        s_view_play, s_view_reject, s_view_sleep, s_view_ota,
    };
    for (lv_obj_t *v : views) {
        if (v == active) lv_obj_clear_flag(v, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(v, LV_OBJ_FLAG_HIDDEN);
    }
}

void build_idle_view(lv_obj_t *scr)
{
    s_view_idle = make_fullscreen_layer(scr);
    lv_obj_add_flag(s_view_idle, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_view_idle, on_tap_to_talk, LV_EVENT_CLICKED, nullptr);

    s_img_idle = create_bunny_image(s_view_idle, &s_bunny_large[BUNNY_STATE_IDLE][0], -74);

    s_idle_title = lv_label_create(s_view_idle);
    lv_label_set_text(s_idle_title, "Bé Thỏ Kể Chuyện");
    lv_obj_set_width(s_idle_title, 260);
    lv_label_set_long_mode(s_idle_title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_idle_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_idle_title, &f20, 0);
    lv_obj_set_style_text_color(s_idle_title, C_CREAM, 0);
    lv_obj_align(s_idle_title, LV_ALIGN_CENTER, 0, 4);

    s_idle_sub = lv_label_create(s_view_idle);
    lv_label_set_text(s_idle_sub, "Chạm vào Bé Thỏ để nghe truyện nhé");
    lv_obj_set_width(s_idle_sub, 248);
    lv_label_set_long_mode(s_idle_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_idle_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_idle_sub, &f16, 0);
    lv_obj_set_style_text_color(s_idle_sub, C_MUTED, 0);
    lv_obj_align(s_idle_sub, LV_ALIGN_CENTER, 0, 38);

    lv_obj_t *mic_btn = create_circle_btn(
        s_view_idle, 76, C_PEACH, LV_SYMBOL_AUDIO, C_BG, &lv_font_montserrat_28);
    lv_obj_align(mic_btn, LV_ALIGN_BOTTOM_MID, 0, -28);
    lv_obj_add_event_cb(mic_btn, on_tap_to_talk, LV_EVENT_CLICKED, nullptr);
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

    /* Animated compact Bé Thỏ reading storybook + flanking - / + volume buttons */
    s_img_play = create_bunny_image(s_view_play, &s_bunny_play[0], -22);

    lv_obj_t *btn_vdown = create_circle_btn(
        s_view_play, 44, C_CARD_SOFT, LV_SYMBOL_MINUS, C_CREAM, &lv_font_montserrat_20);
    lv_obj_align(btn_vdown, LV_ALIGN_CENTER, -110, -22);
    lv_obj_add_event_cb(btn_vdown, on_vol_down, LV_EVENT_CLICKED, nullptr);

    lv_obj_t *btn_vup = create_circle_btn(
        s_view_play, 44, C_CARD_SOFT, LV_SYMBOL_PLUS, C_CREAM, &lv_font_montserrat_20);
    lv_obj_align(btn_vup, LV_ALIGN_CENTER, 110, -22);
    lv_obj_add_event_cb(btn_vup, on_vol_up, LV_EVENT_CLICKED, nullptr);

    /* Three large kid-friendly controls at bottom: [Tạm dừng/Phát], [Nói], [Khác] */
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
    lv_obj_align(s_sleep_clock, LV_ALIGN_TOP_MID, 0, 30);
    lv_obj_add_flag(s_sleep_clock, LV_OBJ_FLAG_HIDDEN);

    /* Start neutral (awake idle bunny, no Zzz) until real local time is synced */
    s_img_sleep = create_bunny_image(s_view_sleep, &s_bunny_large[neutral->sleep_bunny_state][0], -48);

    s_sleep_title = lv_label_create(s_view_sleep);
    lv_label_set_text(s_sleep_title, neutral->headline);
    lv_obj_set_width(s_sleep_title, 264);
    lv_label_set_long_mode(s_sleep_title, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_sleep_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_sleep_title, &f20, 0);
    lv_obj_set_style_text_color(s_sleep_title, C_CREAM, 0);
    lv_obj_align(s_sleep_title, LV_ALIGN_CENTER, 0, 40);

    s_sleep_sub = lv_label_create(s_view_sleep);
    lv_label_set_text(s_sleep_sub, neutral->sleep_subtitle);
    lv_obj_set_width(s_sleep_sub, 246);
    lv_label_set_long_mode(s_sleep_sub, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(s_sleep_sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_sleep_sub, &f16, 0);
    lv_obj_set_style_text_color(s_sleep_sub, C_MUTED, 0);
    lv_obj_align(s_sleep_sub, LV_ALIGN_CENTER, 0, 82);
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

void build_parent_overlay(lv_obj_t *scr)
{
    /* Invisible 3-second hold zone along top edge */
    s_parent_zone = lv_obj_create(scr);
    lv_obj_remove_style_all(s_parent_zone);
    lv_obj_set_size(s_parent_zone, 180, 48);
    lv_obj_align(s_parent_zone, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_add_flag(s_parent_zone, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(s_parent_zone, on_parent_zone_event, LV_EVENT_ALL, nullptr);

    s_parent_modal = lv_obj_create(scr);
    lv_obj_set_size(s_parent_modal, 286, 276);
    lv_obj_center(s_parent_modal);
    lv_obj_set_style_radius(s_parent_modal, 24, 0);
    lv_obj_set_style_bg_color(s_parent_modal, C_CARD, 0);
    lv_obj_set_style_bg_opa(s_parent_modal, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_parent_modal, 2, 0);
    lv_obj_set_style_border_color(s_parent_modal, C_PEACH, 0);
    lv_obj_set_style_pad_all(s_parent_modal, 16, 0);
    lv_obj_clear_flag(s_parent_modal, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s_parent_modal, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *hdr = lv_label_create(s_parent_modal);
    lv_label_set_text(hdr, "Menu Phụ Huynh");
    lv_obj_set_style_text_font(hdr, &f20, 0);
    lv_obj_set_style_text_color(hdr, C_PEACH, 0);
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 0);

    s_parent_info = lv_label_create(s_parent_modal);
    lv_label_set_text(s_parent_info, "");
    lv_obj_set_width(s_parent_info, 250);
    lv_label_set_long_mode(s_parent_info, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_parent_info, &f16, 0);
    lv_obj_set_style_text_color(s_parent_info, C_CREAM, 0);
    lv_obj_align(s_parent_info, LV_ALIGN_TOP_LEFT, 0, 32);

    lv_obj_t *btn_ota = lv_button_create(s_parent_modal);
    lv_obj_set_size(btn_ota, 134, 42);
    lv_obj_set_style_radius(btn_ota, 14, 0);
    lv_obj_set_style_bg_color(btn_ota, C_PEACH, 0);
    lv_obj_align(btn_ota, LV_ALIGN_BOTTOM_LEFT, 0, 0);
    lv_obj_add_event_cb(btn_ota, on_parent_check_ota, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *ota_lbl = lv_label_create(btn_ota);
    lv_label_set_text(ota_lbl, "Kiểm tra OTA");
    lv_obj_set_style_text_font(ota_lbl, &f16, 0);
    lv_obj_set_style_text_color(ota_lbl, C_BG, 0);
    lv_obj_center(ota_lbl);

    lv_obj_t *btn_close = lv_button_create(s_parent_modal);
    lv_obj_set_size(btn_close, 100, 42);
    lv_obj_set_style_radius(btn_close, 14, 0);
    lv_obj_set_style_bg_color(btn_close, C_CARD_SOFT, 0);
    lv_obj_align(btn_close, LV_ALIGN_BOTTOM_RIGHT, 0, 0);
    lv_obj_add_event_cb(btn_close, on_parent_close, LV_EVENT_CLICKED, nullptr);
    lv_obj_t *cls_lbl = lv_label_create(btn_close);
    lv_label_set_text(cls_lbl, "Đóng");
    lv_obj_set_style_text_font(cls_lbl, &f16, 0);
    lv_obj_set_style_text_color(cls_lbl, C_CREAM, 0);
    lv_obj_center(cls_lbl);
}

void update_bunny_animation(app_mode_t mode, day_slot_t slot, bool paused)
{
    if (!s_sprites_ready) return;
    const day_slot_info_t *sinfo = time_of_day_slot_info(slot);
    bool sleeping_anim = (mode == APP_MODE_SLEEP && sinfo->is_sleeping_anim);
    int speed_div = sleeping_anim ? 6 : 4;
    int frame = paused ? 0 : ((s_anim_tick / speed_div) % BUNNY_FRAMES_PER_STATE);

    bunny_state_t target_state = BUNNY_STATE_IDLE;
    switch (mode) {
    case APP_MODE_IDLE:      target_state = sinfo->idle_bunny_state; break;
    case APP_MODE_LISTENING: target_state = BUNNY_STATE_LISTENING; break;
    case APP_MODE_THINKING:  target_state = BUNNY_STATE_THINKING; break;
    case APP_MODE_PLAYING:   target_state = BUNNY_STATE_PLAYING; break;
    case APP_MODE_REJECT:    target_state = BUNNY_STATE_REJECT; break;
    case APP_MODE_SLEEP:     target_state = sinfo->sleep_bunny_state; break;
    default:                 return;
    }

    if (frame == s_last_sprite_frame && (int)target_state == s_last_bunny_state && mode == s_last_mode) {
        return;
    }
    s_last_sprite_frame = frame;
    s_last_bunny_state = (int)target_state;

    switch (mode) {
    case APP_MODE_IDLE:
        lv_image_set_src(s_img_idle, &s_bunny_large[target_state][frame]);
        break;
    case APP_MODE_LISTENING:
        lv_image_set_src(s_img_listen, &s_bunny_large[BUNNY_STATE_LISTENING][frame]);
        break;
    case APP_MODE_THINKING:
        lv_image_set_src(s_img_think, &s_bunny_large[BUNNY_STATE_THINKING][frame]);
        break;
    case APP_MODE_PLAYING:
        lv_image_set_src(s_img_play, &s_bunny_play[frame]);
        break;
    case APP_MODE_REJECT:
        lv_image_set_src(s_img_reject, &s_bunny_large[BUNNY_STATE_REJECT][frame]);
        break;
    case APP_MODE_SLEEP:
        lv_image_set_src(s_img_sleep, &s_bunny_large[target_state][frame]);
        break;
    default:
        break;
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

    /* Hidden 3-second top-edge press check */
    if (s_parent_pressing && (now - s_parent_press_us) >= kParentHoldUs) {
        s_parent_pressing = false;
        open_parent_modal(snap);
    }

    /* Connectivity indicator dot at top */
    lv_color_t dot_c = snap.backend_ok ? C_MINT : (snap.wifi_connected ? C_PEACH : C_CORAL);
    lv_obj_set_style_bg_color(s_status_dot, dot_c, 0);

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
        switch (snap.mode) {
        case APP_MODE_IDLE:      show_only_view(s_view_idle); break;
        case APP_MODE_LISTENING: show_only_view(s_view_listen); break;
        case APP_MODE_THINKING:  show_only_view(s_view_think); break;
        case APP_MODE_PLAYING:   show_only_view(s_view_play); break;
        case APP_MODE_REJECT:    show_only_view(s_view_reject); break;
        case APP_MODE_SLEEP:     show_only_view(s_view_sleep); break;
        case APP_MODE_OTA:       show_only_view(s_view_ota); break;
        }
        lv_obj_move_foreground(s_parent_zone);
        if (!lv_obj_has_flag(s_parent_modal, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_move_foreground(s_parent_modal);
        }
    }

    update_bunny_animation(snap.mode, slot, snap.mode == APP_MODE_PLAYING && snap.play_paused);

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
        bool dim = !snap.play_paused && (now - snap.last_touch_us) >= kAutoDimAfterUs &&
                   (now - snap.play_started_us) >= kAutoDimAfterUs;
        apply_brightness(dim ? kBrightDimPlay : kBrightNormal);
        apply_screen_bg(0x1A1D3A);

        lv_obj_set_style_arc_color(s_ring_arc, C_PEACH, LV_PART_INDICATOR);
        int sweep = (int)snap.play_progress_pct * 360 / 100;
        lv_arc_set_angles(s_ring_arc, 270, (270 + (sweep > 0 ? sweep : 4)) % 360);
        lv_label_set_text(s_play_title, snap.story_title[0] ? snap.story_title : "Truyện cổ tích");
        lv_label_set_text(s_play_status, snap.play_paused ? "Đang tạm dừng" : "Đang kể chuyện");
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

    /* 360-degree outer progress / waveform arc */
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
    lv_obj_align(s_status_dot, LV_ALIGN_TOP_MID, 0, 18);

    build_idle_view(scr);
    build_listen_view(scr);
    build_think_view(scr);
    build_play_view(scr);
    build_reject_view(scr);
    build_sleep_view(scr);
    build_ota_view(scr);
    build_parent_overlay(scr);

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
    lv_obj_align(s_notice_pill, LV_ALIGN_TOP_MID, 0, 38);
    lv_obj_add_flag(s_notice_pill, LV_OBJ_FLAG_HIDDEN);

    s_notice_lbl = lv_label_create(s_notice_pill);
    lv_label_set_text(s_notice_lbl, "");
    lv_obj_set_style_text_font(s_notice_lbl, &f16, 0);
    lv_obj_set_style_text_color(s_notice_lbl, C_CREAM, 0);

    show_only_view(s_view_idle);
    apply_brightness(kBrightNormal);
    lv_timer_create(ui_tick_cb, 80, nullptr);
}
