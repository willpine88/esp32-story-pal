/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "time_of_day.h"

#ifdef __cplusplus
extern "C" {
#endif

#define STORY_PAL_APP_VERSION "0.8.8"
#define MAX_MISSION_TASKS 4

typedef enum {
    APP_MODE_IDLE = 0,
    APP_MODE_LISTENING,
    APP_MODE_THINKING,
    APP_MODE_PLAYING,
    APP_MODE_REJECT,
    APP_MODE_SLEEP,
    APP_MODE_OTA,
    APP_MODE_TASK_ACTIVE,
    APP_MODE_TASK_PENDING,
    APP_MODE_TASK_RESULT,
    APP_MODE_NO_CARROTS,
    APP_MODE_PARENT_HOME,
    APP_MODE_POWER_MENU,
    APP_MODE_POWER_TRANSITION,
} app_mode_t;

typedef enum {
    TASK_ICON_EAT = 0,
    TASK_ICON_BRUSH,
    TASK_ICON_TIDY,
    TASK_ICON_BEDTIME,
    TASK_ICON_STAR,
} task_icon_t;

typedef struct {
    int max_volume;
    int sleep_timer_minutes;
    int vad_silence_ms;
    float vad_threshold;
    char active_skill[32];
    char ota_version[48];
    day_slot_config_t day_slots;
    int preview_free_sec;
    int max_previews_per_turn;
    int stars_per_carrot;
    int daily_listening_cap;
    int parent_confirm_hold_ms;
    int screen_rotation;
    int battery_dim_minutes;
    int battery_sleep_minutes;
    int battery_capacity_mah;
    char low_battery_tts_url[128];
} device_config_t;

typedef enum {
    POWER_MODE_AWAKE = 0,
    POWER_MODE_DIM,
    POWER_MODE_SLEEPING,
    POWER_MODE_OFF,
} power_mode_t;

typedef enum {
    POWER_TRANSITION_NONE = 0,
    POWER_TRANSITION_SLEEP,
    POWER_TRANSITION_POWEROFF,
    POWER_TRANSITION_CRITICAL_OFF,
} power_transition_kind_t;

typedef struct {
    power_mode_t mode;
    power_transition_kind_t transition_kind;
    bool on_battery;
    bool low_fps_idle;
    bool wifi_modem_sleep;
    int wifi_ps_level;          /* 0=NONE, 1=MIN_MODEM, 2=MAX_MODEM */
    int last_sleep_avg_ma;
} power_state_t;

typedef enum {
    BATTERY_LEVEL_UNKNOWN = 0,
    BATTERY_LEVEL_NO_BATTERY,
    BATTERY_LEVEL_NORMAL,
    BATTERY_LEVEL_LOW,
    BATTERY_LEVEL_CRITICAL,
    BATTERY_LEVEL_CHARGING,
    BATTERY_LEVEL_FULL,
} battery_level_t;

typedef struct {
    bool valid;
    bool gauge_ok;
    bool present;
    bool usb_present;
    bool charging;
    bool charge_done;
    battery_level_t level;
    int percent;                /* Smoothed 0..100 (-1 when unknown/no battery) */
    int raw_percent;            /* Unsmoothed 0..100 (-1 when unknown/no battery) */
    int voltage_mv;
    int current_ma;
    int average_current_ma;
    int remaining_mah;          /* BQ27220 RemainingCapacity() in mAh (0 if N/A) */
    int full_mah;               /* BQ27220 FullChargeCapacity() in mAh (0 if N/A) */
    int design_mah;             /* BQ27220 DesignCapacity() in mAh (0 if N/A) */
    int time_to_empty_min;      /* -1 if N/A */
    int time_to_full_min;       /* -1 if N/A */
    float temperature_c;
    int64_t updated_us;
} battery_state_t;

typedef struct {
    char id[24];
    char name[48];
    char tip[96];
    task_icon_t icon;
    int duration_min;
    int reward_carrots;
    int penalty_carrots;
    int current_streak;
    bool enabled;
} mission_task_def_t;

typedef struct {
    int id;
    char task_id[24];
    char task_name[48];
    task_icon_t icon;
    int duration_sec;
    int remaining_sec;
    int reward_carrots;
    int penalty_carrots;
    bool active;
    bool pending;
    int64_t anchor_us;
    int anchor_remaining_sec;
    bool warn5m_fired;
    int last_brush_cue_sec;
} mission_run_state_t;

typedef struct {
    int carrots;
    int stars;
    int stars_per_carrot;
    int turns_used_today;
    int daily_listening_cap;
    int carrots_deducted_today;
    int max_daily_deduction;
    bool onboarding_active;
    int onboarding_days_left;
    bool can_listen;
    char blocked_reason[16];
    bool synced_once;
    char suggested_task_name[48];
    int suggested_task_reward;
} wallet_state_t;

typedef struct {
    int run_id;
    bool is_good;
    bool is_star_bonus;
    char task_name[48];
    int carrots_delta;
    int streak_bonus;
    char note[96];
    int64_t show_until_us;
} mission_result_state_t;

typedef struct {
    bool turn_paid;
    int previews_used;
    int64_t elapsed_play_ms;
    bool switch_confirm_open;
} story_turn_state_t;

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
    int64_t idle_since_us;
    int sleep_timer_override_minutes;
    int64_t play_started_us;
    int64_t last_touch_us;

    wallet_state_t wallet;
    int task_count;
    mission_task_def_t tasks[MAX_MISSION_TASKS];
    mission_run_state_t active_run;
    mission_run_state_t pending_run;
    mission_result_state_t result_view;
    story_turn_state_t story_turn;
    battery_state_t battery;
    power_state_t power;
} app_state_snapshot_t;

void app_state_init(void);
void app_state_get(app_state_snapshot_t *out);

void app_state_set_mode(app_mode_t mode);
app_mode_t app_state_get_mode(void);
const char *app_mode_name(app_mode_t mode);
void app_state_tick_sleep_timer(int64_t now_us, bool audio_active);

void app_state_set_wifi(bool connected, const char *ip, int rssi);
void app_state_set_backend(const char *host, bool ok);
void app_state_set_config(const device_config_t *cfg);
void app_state_get_config(device_config_t *out);
void app_state_mark_ota_valid_flag(bool marked);

void app_state_set_volume(int vol);
int app_state_get_volume(void);
void app_state_set_mic_level(uint8_t level);
void app_state_set_speak_level(uint8_t level);
uint8_t app_state_get_speak_level(void);
void app_state_set_play_info(const char *story_id, const char *title, bool paused, uint8_t pct);
void app_state_set_play_progress(uint8_t pct);
void app_state_set_play_paused(bool paused);
void app_state_set_reply(const char *transcript, const char *reply_text);
void app_state_set_notice(const char *msg, int duration_ms);
void app_state_set_ota_progress(const char *ver, uint8_t pct);
void app_state_set_sleep_timer_minutes(int minutes);
int64_t app_state_get_sleep_deadline_us(void);
void app_state_touch_activity(void);

/* Mission, wallet & story-turn state helpers */
void app_state_set_wallet(const wallet_state_t *w);
void app_state_get_wallet(wallet_state_t *out);
void app_state_set_tasks(const mission_task_def_t *tasks, int count);
void app_state_set_active_run(const mission_run_state_t *run);
void app_state_set_pending_run(const mission_run_state_t *run);
void app_state_set_result_view(const mission_result_state_t *res);

void app_state_reset_story_turn(bool turn_paid);
void app_state_set_story_turn_paid(bool paid);
void app_state_add_story_play_ms(int64_t delta_ms);
void app_state_inc_story_preview(void);
void app_state_set_switch_confirm(bool open);
void app_state_get_story_turn(story_turn_state_t *out);

void app_state_set_battery(const battery_state_t *bat);
void app_state_get_battery(battery_state_t *out);
void app_state_set_power(const power_state_t *pwr);
void app_state_get_power(power_state_t *out);
const char *power_mode_name(power_mode_t pm);
void app_state_flush_nvs(void);

void utf8_copy(char *dst, size_t cap, const char *src);

#ifdef __cplusplus
}
#endif
