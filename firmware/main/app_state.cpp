/* SPDX-License-Identifier: Apache-2.0 */
#include "app_state.h"

#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

namespace {

SemaphoreHandle_t s_lock;
app_state_snapshot_t s_state;

int clamp_int(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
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
    s_state.cfg.vad_silence_ms = 1500;
    s_state.cfg.vad_threshold = 0.025f;
    utf8_copy(s_state.cfg.active_skill, sizeof(s_state.cfg.active_skill), "fairy_tale");
    day_slot_config_defaults(&s_state.cfg.day_slots);
    utf8_copy(s_state.backend_host, sizeof(s_state.backend_host), CONFIG_STORY_PAL_SERVER_HOST);
    s_state.current_volume = 90;
    s_state.last_touch_us = esp_timer_get_time();
}

void app_state_get(app_state_snapshot_t *out)
{
    if (!out || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_state;
    xSemaphoreGive(s_lock);
}

void app_state_set_mode(app_mode_t mode)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.mode = mode;
    if (mode == APP_MODE_PLAYING) {
        s_state.play_started_us = esp_timer_get_time();
    } else if (mode != APP_MODE_LISTENING) {
        s_state.mic_level = 0;
    }
    xSemaphoreGive(s_lock);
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
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.cfg = *cfg;
    s_state.cfg.max_volume = clamp_int(s_state.cfg.max_volume, 10, 100);
    s_state.cfg.vad_silence_ms = clamp_int(s_state.cfg.vad_silence_ms, 500, 5000);
    if (!day_slot_config_is_valid(&s_state.cfg.day_slots)) {
        day_slot_config_defaults(&s_state.cfg.day_slots);
    }
    if (s_state.current_volume > s_state.cfg.max_volume) {
        s_state.current_volume = s_state.cfg.max_volume;
    }
    xSemaphoreGive(s_lock);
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
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (minutes <= 0) {
        s_state.sleep_deadline_us = 0;
    } else {
        s_state.sleep_deadline_us = esp_timer_get_time() + (int64_t)minutes * 60LL * 1000000LL;
    }
    xSemaphoreGive(s_lock);
}

void app_state_touch_activity(void)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_state.last_touch_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
}
