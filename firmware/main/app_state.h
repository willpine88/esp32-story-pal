/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "time_of_day.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORY_PAL_APP_VERSION "0.3.0"

typedef enum {
    APP_MODE_IDLE = 0,
    APP_MODE_LISTENING,
    APP_MODE_THINKING,
    APP_MODE_PLAYING,
    APP_MODE_REJECT,
    APP_MODE_SLEEP,
    APP_MODE_OTA,
} app_mode_t;

typedef struct {
    int max_volume;
    int sleep_timer_minutes;
    int vad_silence_ms;
    float vad_threshold;
    char active_skill[32];
    char ota_version[48];
    day_slot_config_t day_slots;
} device_config_t;

typedef struct {
    app_mode_t mode;
    device_config_t cfg;
    bool wifi_connected;
    int rssi;
    char ip_str[20];
    char backend_host[64];
    bool backend_ok;
    bool ota_valid_marked;
    int current_volume;
    bool play_paused;
    uint8_t mic_level;
    uint8_t play_progress_pct;
    uint8_t ota_progress_pct;
    char ota_target_ver[48];
    char story_id[48];
    char story_title[160];
    char reply_text[200];
    char transcript[160];
    char notice_text[120];
    int64_t notice_until_us;
    int64_t sleep_deadline_us;
    int64_t play_started_us;
    int64_t last_touch_us;
} app_state_snapshot_t;

void app_state_init(void);
void app_state_get(app_state_snapshot_t *out);

void app_state_set_mode(app_mode_t mode);
app_mode_t app_state_get_mode(void);

void app_state_set_wifi(bool connected, const char *ip, int rssi);
void app_state_set_backend(const char *host, bool ok);
void app_state_set_config(const device_config_t *cfg);
void app_state_get_config(device_config_t *out);
void app_state_mark_ota_valid_flag(bool marked);

void app_state_set_volume(int vol);
int app_state_get_volume(void);
void app_state_set_mic_level(uint8_t level);
void app_state_set_play_info(const char *story_id, const char *title, bool paused, uint8_t pct);
void app_state_set_play_progress(uint8_t pct);
void app_state_set_play_paused(bool paused);
void app_state_set_reply(const char *transcript, const char *reply_text);
void app_state_set_notice(const char *msg, int duration_ms);
void app_state_set_ota_progress(const char *ver, uint8_t pct);
void app_state_set_sleep_timer_minutes(int minutes);
void app_state_touch_activity(void);

void utf8_copy(char *dst, size_t cap, const char *src);

#ifdef __cplusplus
}
#endif
