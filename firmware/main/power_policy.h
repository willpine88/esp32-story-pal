/* SPDX-License-Identifier: Apache-2.0
 * Pure C/C++ battery power-saving, inactivity dim/auto-sleep, and critical-battery cutoff policy.
 * No ESP-IDF/LVGL dependencies so host unit tests can verify every state transition. */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "app_state.h"
#include "sleep_policy.h"

#ifdef __cplusplus
extern "C" {
#endif

#define POWER_CRIT_SHUTDOWN_PCT    5
#define POWER_CRIT_SHUTDOWN_MV     3400
#define POWER_WAKE_MIN_PCT         8
#define POWER_WAKE_MIN_MV          3550

typedef enum {
    POWER_WIFI_PS_NONE = 0,
    POWER_WIFI_PS_MIN = 1,
    POWER_WIFI_PS_MAX = 2,
} power_wifi_ps_t;

typedef struct {
    bool on_battery;
    bool busy;
    bool want_high_perf;          /* 240 MHz + no auto light sleep (USB, audio, voice, OTA) */
    bool want_modem_sleep;        /* True whenever Wi-Fi PS is MIN or MAX modem sleep */
    power_wifi_ps_t want_wifi_ps; /* NONE (USB/voice/OTA), MIN (story/task), MAX (battery idle) */
    bool want_auto_light_sleep;   /* Allow esp_pm tickless auto light sleep when idle on battery */
    bool want_low_fps;            /* Reduced idle face FPS on battery */
    bool dim_active;              /* Inactivity dim on battery */
    bool should_auto_sleep;       /* Inactivity hardware light sleep on battery */
    bool should_critical_off;     /* Critical <5% or <3.4V battery protection cutoff */
    power_mode_t power_mode;
} power_policy_eval_t;

static inline bool power_policy_is_on_battery(const battery_state_t *bat)
{
    if (!bat || !bat->valid || !bat->present) return false;
    if (bat->usb_present || bat->charging || bat->charge_done) return false;
    return true;
}

static inline bool power_policy_needs_high_perf(app_mode_t mode, bool audio_active)
{
    if (audio_active) return true;
    switch (mode) {
    case APP_MODE_LISTENING:
    case APP_MODE_THINKING:
    case APP_MODE_PLAYING:
    case APP_MODE_OTA:
    case APP_MODE_POWER_TRANSITION:
        return true;
    default:
        return false;
    }
}

/* True if critical battery (<5% or <3.4V while discharging) requires immediate protection shutdown. */
static inline bool power_policy_is_critical_cutoff(const battery_state_t *bat)
{
    if (!power_policy_is_on_battery(bat)) return false;
    if (bat->percent >= 0 && bat->percent < POWER_CRIT_SHUTDOWN_PCT) return true;
    if (bat->voltage_mv > 2500 && bat->voltage_mv < POWER_CRIT_SHUTDOWN_MV) return true;
    return false;
}

/* After a critical-battery cutoff, refuse full wake unless USB is attached or battery recovered. */
static inline bool power_policy_should_refuse_wake(const battery_state_t *bat)
{
    if (!bat || !bat->valid || !bat->present) return false;
    if (bat->usb_present || bat->charging || bat->charge_done) return false;
    if (bat->percent >= 0 && bat->percent < POWER_WAKE_MIN_PCT) return true;
    if (bat->voltage_mv > 2500 && bat->voltage_mv < POWER_WAKE_MIN_MV) return true;
    return false;
}

/* Evaluate battery power-saving & protection state.
 * Note: On USB (!on_battery), keeps current behavior (full perf, no battery auto-dim/sleep). */
static inline power_policy_eval_t power_policy_eval(
    const battery_state_t *bat,
    const sleep_activity_t *act,
    int64_t now_us,
    int64_t last_activity_us,
    int battery_dim_minutes,
    int battery_sleep_minutes)
{
    power_policy_eval_t ev = {};
    ev.on_battery = power_policy_is_on_battery(bat);
    ev.busy = sleep_policy_is_busy(act);

    app_mode_t mode = act ? act->mode : APP_MODE_IDLE;
    bool audio_active = act ? act->audio_active : false;

    if (!ev.on_battery) {
        ev.want_high_perf = true;
        ev.want_modem_sleep = false;
        ev.want_wifi_ps = POWER_WIFI_PS_NONE;
        ev.want_auto_light_sleep = false;
        ev.want_low_fps = false;
        ev.dim_active = false;
        ev.should_auto_sleep = false;
        ev.should_critical_off = false;
        ev.power_mode = POWER_MODE_AWAKE;
        return ev;
    }

    ev.should_critical_off = power_policy_is_critical_cutoff(bat);
    ev.want_high_perf = power_policy_needs_high_perf(mode, audio_active);

    /* Wi-Fi power save selection on battery:
     * - NONE: voice listening/thinking/upload, audio/story playback, OTA, power transitions.
     * - MIN_MODEM: active/pending tasks, parent/power menu, and resting idle (with auto light sleep). */
    bool needs_no_ps = (audio_active || mode == APP_MODE_PLAYING ||
                        mode == APP_MODE_LISTENING || mode == APP_MODE_THINKING ||
                        mode == APP_MODE_OTA || mode == APP_MODE_POWER_TRANSITION);
    if (needs_no_ps) {
        ev.want_wifi_ps = POWER_WIFI_PS_NONE;
    } else if (ev.busy || mode == APP_MODE_PARENT_HOME || mode == APP_MODE_POWER_MENU) {
        ev.want_wifi_ps = POWER_WIFI_PS_MIN;
    } else {
        ev.want_wifi_ps = POWER_WIFI_PS_MAX;
    }
    ev.want_modem_sleep = (ev.want_wifi_ps != POWER_WIFI_PS_NONE);
    ev.want_auto_light_sleep = !ev.want_high_perf;

    int64_t idle_sec = 0;
    if (!ev.busy && last_activity_us > 0 && now_us > last_activity_us) {
        idle_sec = (now_us - last_activity_us) / 1000000LL;
    }

    /* Reduce idle face FPS after 6 s without touch while truly idle on battery. */
    ev.want_low_fps = (!ev.busy && idle_sec >= 6);

    int dim_sec = battery_dim_minutes > 0 ? battery_dim_minutes * 60 : 0;
    int sleep_sec = battery_sleep_minutes > 0 ? battery_sleep_minutes * 60 : 0;

    if (!ev.busy && dim_sec > 0 && idle_sec >= dim_sec) {
        ev.dim_active = true;
    }

    if (!ev.busy && sleep_sec > 0) {
        int eff_sleep_sec = sleep_sec;
        if (dim_sec > 0 && eff_sleep_sec < dim_sec) {
            eff_sleep_sec = dim_sec;
        }
        if (idle_sec >= eff_sleep_sec) {
            ev.should_auto_sleep = true;
        }
    }

    ev.power_mode = ev.dim_active ? POWER_MODE_DIM : POWER_MODE_AWAKE;
    return ev;
}

#ifdef __cplusplus
}
#endif
