/* SPDX-License-Identifier: Apache-2.0 */
#include "app_state.h"

#include <atomic>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "sdkconfig.h"
#include "sleep_policy.h"

static const char *TAG = "app_state";

namespace {

SemaphoreHandle_t s_lock;
app_state_snapshot_t s_state;
std::atomic<uint8_t> s_speak_level{0};

int clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

int normalize_screen_rotation(int deg)
{
    if (deg == 0 || deg == 90 || deg == 180 || deg == 270) return deg;
    return 90;
}

void seed_default_tasks_locked(void)
{
    s_state.task_count = 4;
    struct {
        const char *id;
        const char *name;
        const char *tip;
        task_icon_t icon;
        int dur;
        int rew;
        int pen;
    } defs[4] = {
        {"eat", "Ăn cơm", "Ngồi ăn ngoan, tự xúc", TASK_ICON_EAT, 30, 1, 1},
        {"brush", "Đánh răng", "Đánh đều các mặt răng 2 phút", TASK_ICON_BRUSH, 2, 1, 0},
        {"tidy", "Dọn đồ chơi", "Cất đồ chơi gọn vào hộp", TASK_ICON_TIDY, 10, 1, 1},
        {"bedtime", "Đi ngủ đúng giờ", "Lên giường đúng giờ ngủ đêm", TASK_ICON_BEDTIME, 15, 1, 1},
    };
    for (int i = 0; i < 4; i++) {
        utf8_copy(s_state.tasks[i].id, sizeof(s_state.tasks[i].id), defs[i].id);
        utf8_copy(s_state.tasks[i].name, sizeof(s_state.tasks[i].name), defs[i].name);
        utf8_copy(s_state.tasks[i].tip, sizeof(s_state.tasks[i].tip), defs[i].tip);
        s_state.tasks[i].icon = defs[i].icon;
        s_state.tasks[i].duration_min = defs[i].dur;
        s_state.tasks[i].reward_carrots = defs[i].rew;
        s_state.tasks[i].penalty_carrots = defs[i].pen;
        s_state.tasks[i].enabled = true;
    }
}

void load_wallet_nvs_locked(void)
{
    nvs_handle_t h = 0;
    if (nvs_open("mission", NVS_READONLY, &h) != ESP_OK) return;
    int32_t v = 0;
    if (nvs_get_i32(h, "carrots", &v) == ESP_OK && v >= 0 && v <= 999) {
        s_state.wallet.carrots = (int)v;
    }
    if (nvs_get_i32(h, "stars", &v) == ESP_OK && v >= 0 && v <= 50) {
        s_state.wallet.stars = (int)v;
    }
    if (nvs_get_i32(h, "turns", &v) == ESP_OK && v >= 0 && v <= 50) {
        s_state.wallet.turns_used_today = (int)v;
    }
    if (nvs_get_i32(h, "screen_rot", &v) == ESP_OK &&
        (v == 0 || v == 90 || v == 180 || v == 270)) {
        s_state.cfg.screen_rotation = (int)v;
    }
    if (nvs_get_i32(h, "bat_cap_mah", &v) == ESP_OK && v >= 200 && v <= 10000) {
        s_state.cfg.battery_capacity_mah = (int)v;
    }
    nvs_close(h);
}

void save_wallet_nvs_values(int carrots, int stars, int turns)
{
    nvs_handle_t h = 0;
    if (nvs_open("mission", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "carrots", carrots);
    nvs_set_i32(h, "stars", stars);
    nvs_set_i32(h, "turns", turns);
    nvs_commit(h);
    nvs_close(h);
}

void save_screen_rotation_nvs(int degrees)
{
    nvs_handle_t h = 0;
    if (nvs_open("mission", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "screen_rot", degrees);
    nvs_commit(h);
    nvs_close(h);
}

void save_battery_capacity_nvs(int capacity_mah)
{
    nvs_handle_t h = 0;
    if (nvs_open("mission", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "bat_cap_mah", capacity_mah);
    nvs_commit(h);
    nvs_close(h);
}

} // namespace

void utf8_copy(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t i = 0;
    while (src[i] && i + 1 < cap) {
        unsigned char c = (unsigned char)src[i];
        size_t clen = 1;
        if ((c & 0xE0) == 0xC0) clen = 2;
        else if ((c & 0xF0) == 0xE0) clen = 3;
        else if ((c & 0xF8) == 0xF0) clen = 4;
        if (i + clen >= cap) break;
        for (size_t k = 0; k < clen && src[i + k]; k++) {
            dst[i + k] = src[i + k];
        }
        i += clen;
    }
    dst[i] = '\0';
}

void app_state_init(void)
{
    s_lock = xSemaphoreCreateMutex();
    memset(&s_state, 0, sizeof(s_state));
    s_state.mode = APP_MODE_IDLE;
    s_state.cfg.max_volume = 95;
    s_state.cfg.sleep_timer_minutes = 20;
    s_state.cfg.vad_silence_ms = 950;
    s_state.cfg.vad_threshold = 0.025f;
    s_state.cfg.preview_free_sec = 30;
    s_state.cfg.max_previews_per_turn = 3;
    s_state.cfg.stars_per_carrot = 5;
    s_state.cfg.daily_listening_cap = 6;
    s_state.cfg.parent_confirm_hold_ms = 1500;
    s_state.cfg.screen_rotation = 90;
    s_state.cfg.battery_dim_minutes = 2;
    s_state.cfg.battery_sleep_minutes = 10;
    s_state.cfg.battery_capacity_mah = 1100;
    utf8_copy(s_state.cfg.active_skill, sizeof(s_state.cfg.active_skill), "fairy_tale");
    day_slot_config_defaults(&s_state.cfg.day_slots);
    utf8_copy(s_state.backend_host, sizeof(s_state.backend_host), CONFIG_STORY_PAL_SERVER_HOST);
    s_state.current_volume = 90;
    s_state.last_touch_us = esp_timer_get_time();

    /* Default wallet cache (updated from NVS & synced from backend) */
    s_state.wallet.carrots = 5;
    s_state.wallet.stars = 0;
    s_state.wallet.stars_per_carrot = 5;
    s_state.wallet.daily_listening_cap = 6;
    s_state.wallet.max_daily_deduction = 2;
    s_state.wallet.onboarding_active = true;
    s_state.wallet.onboarding_days_left = 7;
    s_state.wallet.can_listen = true;
    utf8_copy(s_state.wallet.suggested_task_name, sizeof(s_state.wallet.suggested_task_name), "Đánh răng");
    s_state.wallet.suggested_task_reward = 1;
    seed_default_tasks_locked();
    load_wallet_nvs_locked();

    s_state.battery.level = BATTERY_LEVEL_UNKNOWN;
    s_state.battery.percent = -1;
    s_state.battery.raw_percent = -1;
    s_state.battery.time_to_empty_min = -1;
    s_state.battery.time_to_full_min = -1;
}

void app_state_get(app_state_snapshot_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_state;
    xSemaphoreGive(s_lock);
}

const char *app_mode_name(app_mode_t mode)
{
    switch (mode) {
    case APP_MODE_IDLE:         return "idle";
    case APP_MODE_LISTENING:    return "listen";
    case APP_MODE_THINKING:     return "think";
    case APP_MODE_PLAYING:      return "play";
    case APP_MODE_REJECT:       return "reject";
    case APP_MODE_SLEEP:        return "sleep";
    case APP_MODE_OTA:          return "ota";
    case APP_MODE_TASK_ACTIVE:  return "task";
    case APP_MODE_TASK_PENDING: return "pending";
    case APP_MODE_TASK_RESULT:  return "result";
    case APP_MODE_NO_CARROTS:   return "nocarrot";
    case APP_MODE_PARENT_HOME:  return "parent";
    case APP_MODE_POWER_MENU:   return "power";
    case APP_MODE_POWER_TRANSITION: return "pwr_go";
    default:                    return "other";
    }
}

void app_state_set_mode(app_mode_t mode)
{
    if (!s_lock) return;
    int64_t now = esp_timer_get_time();
    app_mode_t prev = APP_MODE_IDLE;
    bool changed = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    prev = s_state.mode;
    changed = (prev != mode);
    s_state.mode = mode;
    if (mode == APP_MODE_PLAYING) {
        s_state.play_started_us = now;
        s_state.idle_since_us = 0;
        s_state.sleep_deadline_us = 0;
    } else {
        if (mode != APP_MODE_LISTENING) {
            s_state.mic_level = 0;
        }
        s_state.story_turn.switch_confirm_open = false;
        if (mode == APP_MODE_IDLE) {
            if (changed) {
                /* Start fresh idle timer once device is truly idle (evaluated in tick). */
                s_state.idle_since_us = 0;
                s_state.sleep_deadline_us = 0;
                s_state.last_touch_us = now;
            }
        } else {
            s_state.idle_since_us = 0;
            s_state.sleep_deadline_us = 0;
        }
    }
    xSemaphoreGive(s_lock);
    if (changed) {
        ESP_LOGI(TAG, "mode: %s -> %s (t=%lldms)",
                 app_mode_name(prev), app_mode_name(mode), (long long)(now / 1000LL));
    }
}

void app_state_tick_sleep_timer(int64_t now_us, bool audio_active)
{
    if (!s_lock) return;
    app_mode_t prev_mode = APP_MODE_IDLE;
    int eff_min = 0;
    sleep_timer_eval_t ev = {};

    xSemaphoreTake(s_lock, portMAX_DELAY);
    prev_mode = s_state.mode;
    sleep_activity_t act = {};
    act.mode = s_state.mode;
    act.audio_active = audio_active;
    act.active_task = s_state.active_run.active;
    act.pending_task = s_state.pending_run.pending;
    act.switch_confirm_open = s_state.story_turn.switch_confirm_open;

    eff_min = s_state.sleep_timer_override_minutes > 0
                  ? s_state.sleep_timer_override_minutes
                  : s_state.cfg.sleep_timer_minutes;

    ev = sleep_policy_eval_timer(&act,
                                 now_us,
                                 s_state.idle_since_us,
                                 s_state.last_touch_us,
                                 s_state.cfg.sleep_timer_minutes,
                                 s_state.sleep_timer_override_minutes);

    s_state.mode = ev.next_mode;
    s_state.idle_since_us = ev.next_idle_since_us;
    s_state.sleep_deadline_us = ev.next_sleep_deadline_us;
    s_state.sleep_timer_override_minutes = ev.next_override_minutes;
    if (ev.woke_from_sleep && ev.next_mode == APP_MODE_PLAYING) {
        s_state.play_started_us = now_us;
    }
    xSemaphoreGive(s_lock);

    if (ev.entered_sleep) {
        ESP_LOGI(TAG, "idle sleep timer expired (%d min idle) -> mode: %s -> sleep (t=%lldms)",
                 eff_min, app_mode_name(prev_mode), (long long)(now_us / 1000LL));
    } else if (ev.woke_from_sleep) {
        ESP_LOGW(TAG, "activity blocked sleep -> mode: sleep -> %s (audio=%d, t=%lldms)",
                 app_mode_name(ev.next_mode), audio_active ? 1 : 0, (long long)(now_us / 1000LL));
    } else if (ev.idle_armed && eff_min > 0) {
        ESP_LOGI(TAG, "truly idle -> sleep timer armed for %d min (t=%lldms)",
                 eff_min, (long long)(now_us / 1000LL));
    }
}

app_mode_t app_state_get_mode(void)
{
    if (!s_lock) return APP_MODE_IDLE;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    app_mode_t m = s_state.mode;
    xSemaphoreGive(s_lock);
    return m;
}

void app_state_set_wifi(bool connected, const char *ip, int rssi)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.wifi_connected = connected;
    s_state.rssi = rssi;
    utf8_copy(s_state.ip_str, sizeof(s_state.ip_str), connected && ip ? ip : "");
    xSemaphoreGive(s_lock);
}

void app_state_set_backend(const char *host, bool ok)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (host && host[0]) {
        utf8_copy(s_state.backend_host, sizeof(s_state.backend_host), host);
    }
    s_state.backend_ok = ok;
    xSemaphoreGive(s_lock);
}

void app_state_set_config(const device_config_t *cfg)
{
    if (!cfg || !s_lock) return;
    bool rot_changed = false;
    int new_rot = 90;
    bool cap_changed = false;
    int new_cap = 1100;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int prev_rot = s_state.cfg.screen_rotation;
    int prev_cap = s_state.cfg.battery_capacity_mah;
    s_state.cfg = *cfg;
    s_state.cfg.max_volume = clamp_int(s_state.cfg.max_volume, 10, 100);
    s_state.cfg.sleep_timer_minutes = clamp_int(s_state.cfg.sleep_timer_minutes, 0, 180);
    s_state.cfg.vad_silence_ms = clamp_int(s_state.cfg.vad_silence_ms, 500, 5000);
    s_state.cfg.preview_free_sec = clamp_int(s_state.cfg.preview_free_sec, 5, 300);
    s_state.cfg.max_previews_per_turn = clamp_int(s_state.cfg.max_previews_per_turn, 0, 10);
    s_state.cfg.stars_per_carrot = clamp_int(s_state.cfg.stars_per_carrot, 1, 20);
    s_state.cfg.daily_listening_cap = clamp_int(s_state.cfg.daily_listening_cap, 1, 30);
    s_state.cfg.parent_confirm_hold_ms = clamp_int(s_state.cfg.parent_confirm_hold_ms, 0, 5000);
    s_state.cfg.screen_rotation = normalize_screen_rotation(s_state.cfg.screen_rotation);
    s_state.cfg.battery_dim_minutes = clamp_int(s_state.cfg.battery_dim_minutes, 0, 60);
    s_state.cfg.battery_sleep_minutes = clamp_int(s_state.cfg.battery_sleep_minutes, 0, 180);
    if (s_state.cfg.battery_capacity_mah <= 0) {
        s_state.cfg.battery_capacity_mah = prev_cap > 0 ? prev_cap : 1100;
    } else {
        s_state.cfg.battery_capacity_mah = clamp_int(s_state.cfg.battery_capacity_mah, 200, 10000);
    }
    if (s_state.cfg.screen_rotation != prev_rot) {
        rot_changed = true;
        new_rot = s_state.cfg.screen_rotation;
    }
    if (s_state.cfg.battery_capacity_mah != prev_cap) {
        cap_changed = true;
        new_cap = s_state.cfg.battery_capacity_mah;
    }
    if (!day_slot_config_is_valid(&s_state.cfg.day_slots)) {
        day_slot_config_defaults(&s_state.cfg.day_slots);
    }
    if (s_state.current_volume > s_state.cfg.max_volume) {
        s_state.current_volume = s_state.cfg.max_volume;
    }
    xSemaphoreGive(s_lock);
    if (rot_changed) {
        save_screen_rotation_nvs(new_rot);
    }
    if (cap_changed) {
        save_battery_capacity_nvs(new_cap);
    }
}

void app_state_get_config(device_config_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_state.cfg;
    xSemaphoreGive(s_lock);
}

void app_state_mark_ota_valid_flag(bool marked)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.ota_valid_marked = marked;
    xSemaphoreGive(s_lock);
}

void app_state_set_volume(int vol)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.current_volume = clamp_int(vol, 10, s_state.cfg.max_volume);
    xSemaphoreGive(s_lock);
}

int app_state_get_volume(void)
{
    if (!s_lock) return 68;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int v = s_state.current_volume;
    xSemaphoreGive(s_lock);
    return v;
}

void app_state_set_mic_level(uint8_t level)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.mic_level = level > 100 ? 100 : level;
    xSemaphoreGive(s_lock);
}

void app_state_set_speak_level(uint8_t level)
{
    s_speak_level.store(level > 100 ? 100 : level, std::memory_order_relaxed);
}

uint8_t app_state_get_speak_level(void)
{
    return s_speak_level.load(std::memory_order_relaxed);
}

void app_state_set_play_info(const char *story_id, const char *title, bool paused, uint8_t pct)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    utf8_copy(s_state.story_id, sizeof(s_state.story_id), story_id ? story_id : "");
    utf8_copy(s_state.story_title, sizeof(s_state.story_title), title ? title : "");
    s_state.play_paused = paused;
    s_state.play_progress_pct = pct > 100 ? 100 : pct;
    xSemaphoreGive(s_lock);
}

void app_state_set_play_progress(uint8_t pct)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.play_progress_pct = pct > 100 ? 100 : pct;
    xSemaphoreGive(s_lock);
}

void app_state_set_play_paused(bool paused)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.play_paused = paused;
    xSemaphoreGive(s_lock);
}

void app_state_set_reply(const char *transcript, const char *reply_text)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (transcript) utf8_copy(s_state.transcript, sizeof(s_state.transcript), transcript);
    if (reply_text) utf8_copy(s_state.reply_text, sizeof(s_state.reply_text), reply_text);
    xSemaphoreGive(s_lock);
}

void app_state_set_notice(const char *msg, int duration_ms)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    utf8_copy(s_state.notice_text, sizeof(s_state.notice_text), msg ? msg : "");
    s_state.notice_until_us = msg && msg[0]
                                  ? esp_timer_get_time() + (int64_t)duration_ms * 1000LL
                                  : 0;
    xSemaphoreGive(s_lock);
}

void app_state_set_ota_progress(const char *ver, uint8_t pct)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (ver) utf8_copy(s_state.ota_target_ver, sizeof(s_state.ota_target_ver), ver);
    s_state.ota_progress_pct = pct > 100 ? 100 : pct;
    xSemaphoreGive(s_lock);
}

void app_state_set_sleep_timer_minutes(int minutes)
{
    if (!s_lock) return;
    int clamped = clamp_int(minutes, 0, 180);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.sleep_timer_override_minutes = clamped;
    if (clamped <= 0) {
        s_state.sleep_deadline_us = 0;
    }
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "sleep timer override set to %d min (applies only when truly idle)", clamped);
}

int64_t app_state_get_sleep_deadline_us(void)
{
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int64_t d = s_state.sleep_deadline_us;
    xSemaphoreGive(s_lock);
    return d;
}

void app_state_touch_activity(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.last_touch_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
}

void app_state_set_wallet(const wallet_state_t *w)
{
    if (!w || !s_lock) return;
    bool changed = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_state.wallet.carrots != w->carrots || s_state.wallet.stars != w->stars ||
        s_state.wallet.turns_used_today != w->turns_used_today) {
        changed = true;
    }
    s_state.wallet = *w;
    if (s_state.wallet.stars_per_carrot <= 0) s_state.wallet.stars_per_carrot = 5;
    if (s_state.wallet.daily_listening_cap <= 0) s_state.wallet.daily_listening_cap = 6;
    xSemaphoreGive(s_lock);
    if (changed) {
        save_wallet_nvs_values(w->carrots, w->stars, w->turns_used_today);
    }
}

void app_state_get_wallet(wallet_state_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_state.wallet;
    xSemaphoreGive(s_lock);
}

void app_state_set_tasks(const mission_task_def_t *tasks, int count)
{
    if (!tasks || !s_lock) return;
    int n = clamp_int(count, 0, MAX_MISSION_TASKS);
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.task_count = n;
    for (int i = 0; i < n; i++) {
        s_state.tasks[i] = tasks[i];
    }
    xSemaphoreGive(s_lock);
}

void app_state_set_active_run(const mission_run_state_t *run)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (run) {
        s_state.active_run = *run;
    } else {
        memset(&s_state.active_run, 0, sizeof(s_state.active_run));
    }
    xSemaphoreGive(s_lock);
}

void app_state_set_pending_run(const mission_run_state_t *run)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (run) {
        s_state.pending_run = *run;
    } else {
        memset(&s_state.pending_run, 0, sizeof(s_state.pending_run));
    }
    xSemaphoreGive(s_lock);
}

void app_state_set_result_view(const mission_result_state_t *res)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (res) {
        s_state.result_view = *res;
    } else {
        memset(&s_state.result_view, 0, sizeof(s_state.result_view));
    }
    xSemaphoreGive(s_lock);
}

void app_state_reset_story_turn(bool turn_paid)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.story_turn.turn_paid = turn_paid;
    s_state.story_turn.previews_used = 0;
    s_state.story_turn.elapsed_play_ms = 0;
    s_state.story_turn.switch_confirm_open = false;
    xSemaphoreGive(s_lock);
}

void app_state_set_story_turn_paid(bool paid)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.story_turn.turn_paid = paid;
    xSemaphoreGive(s_lock);
}

void app_state_add_story_play_ms(int64_t delta_ms)
{
    if (!s_lock || delta_ms <= 0) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.story_turn.elapsed_play_ms += delta_ms;
    xSemaphoreGive(s_lock);
}

void app_state_inc_story_preview(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.story_turn.previews_used++;
    s_state.story_turn.elapsed_play_ms = 0;
    xSemaphoreGive(s_lock);
}

void app_state_set_switch_confirm(bool open)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.story_turn.switch_confirm_open = open;
    xSemaphoreGive(s_lock);
}

void app_state_get_story_turn(story_turn_state_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_state.story_turn;
    xSemaphoreGive(s_lock);
}

void app_state_set_battery(const battery_state_t *bat)
{
    if (!bat || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.battery = *bat;
    xSemaphoreGive(s_lock);
}

void app_state_get_battery(battery_state_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_state.battery;
    xSemaphoreGive(s_lock);
}

void app_state_set_power(const power_state_t *pwr)
{
    if (!pwr || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.power = *pwr;
    xSemaphoreGive(s_lock);
}

void app_state_get_power(power_state_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_state.power;
    xSemaphoreGive(s_lock);
}

const char *power_mode_name(power_mode_t pm)
{
    switch (pm) {
    case POWER_MODE_AWAKE:    return "awake";
    case POWER_MODE_DIM:      return "dim";
    case POWER_MODE_SLEEPING: return "sleeping";
    case POWER_MODE_OFF:      return "off";
    default:                  return "awake";
    }
}

void app_state_flush_nvs(void)
{
    if (!s_lock) return;
    int carrots = 0, stars = 0, turns = 0, rot = 90;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    carrots = s_state.wallet.carrots;
    stars = s_state.wallet.stars;
    turns = s_state.wallet.turns_used_today;
    rot = s_state.cfg.screen_rotation;
    xSemaphoreGive(s_lock);
    save_wallet_nvs_values(carrots, stars, turns);
    save_screen_rotation_nvs(rot);
}
