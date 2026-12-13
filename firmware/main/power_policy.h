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

/* RTC memory power-state breadcrumb (persisted across deep sleep, WDT/panic/SW resets). */
#define POWER_BC_MAGIC             0x53504243UL /* 'SPBC' */
#define POWER_BC_VERSION           1UL

#define POWER_WAKE_BIT_TOUCH_INT   (1u << 0) /* GPIO4 digital light-sleep wake */
#define POWER_WAKE_BIT_BOOT_BTN    (1u << 1) /* GPIO0 digital light-sleep wake */
#define POWER_WAKE_BIT_TIMER       (1u << 2) /* RTC timer periodic safety wake */
#define POWER_WAKE_BIT_EXT0_BOOT   (1u << 3) /* GPIO0 RTC ext0 deep-sleep wake */
#define POWER_WAKE_BIT_EXT1_TOUCH  (1u << 4) /* GPIO4 RTC ext1 deep-sleep wake */

typedef enum {
    PM_BC_NONE = 0,
    PM_BC_BOOT = 1,
    PM_BC_AWAKE = 2,
    PM_BC_DIM = 3,
    PM_BC_LS_PREP = 4,
    PM_BC_LS_SLEEP = 5,
    PM_BC_LS_WAKE = 6,
    PM_BC_DS_MANUAL = 7,
    PM_BC_DS_CRIT = 8,
    PM_BC_DS_DEBUG = 9,
    PM_BC_DS_TIMER_REARM = 10,
    PM_BC_OTA_REBOOT = 11,
} power_bc_state_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t boot_count;
    uint32_t last_state;
    uint32_t wake_sources_armed;
    uint32_t sleep_seq;
    uint32_t timer_checks;
    uint32_t last_wake_cause;
    int32_t  last_bat_pct;
    int32_t  last_bat_mv;
    uint32_t deep_sleep_reason;
    uint32_t crc;
} power_rtc_breadcrumb_t;

static inline uint32_t power_bc_compute_crc(const power_rtc_breadcrumb_t *bc)
{
    if (!bc) return 0;
    const uint8_t *p = (const uint8_t *)bc;
    /* Hash all bytes preceding the trailing crc field (FNV-1a 32-bit). */
    size_t len = sizeof(power_rtc_breadcrumb_t) - sizeof(uint32_t);
    uint32_t h = 2166136261UL;
    for (size_t i = 0; i < len; ++i) {
        h ^= (uint32_t)p[i];
        h *= 16777619UL;
    }
    return h;
}

static inline bool power_bc_is_valid(const power_rtc_breadcrumb_t *bc)
{
    if (!bc) return false;
    return bc->magic == POWER_BC_MAGIC &&
           bc->version == POWER_BC_VERSION &&
           bc->crc == power_bc_compute_crc(bc);
}

static inline void power_bc_seal(power_rtc_breadcrumb_t *bc)
{
    if (!bc) return;
    bc->magic = POWER_BC_MAGIC;
    bc->version = POWER_BC_VERSION;
    bc->crc = power_bc_compute_crc(bc);
}

static inline void power_bc_init(power_rtc_breadcrumb_t *bc)
{
    if (!bc) return;
    bc->magic = POWER_BC_MAGIC;
    bc->version = POWER_BC_VERSION;
    bc->boot_count = 0;
    bc->last_state = (uint32_t)PM_BC_NONE;
    bc->wake_sources_armed = 0;
    bc->sleep_seq = 0;
    bc->timer_checks = 0;
    bc->last_wake_cause = 0;
    bc->last_bat_pct = -1;
    bc->last_bat_mv = 0;
    bc->deep_sleep_reason = 0;
    bc->crc = power_bc_compute_crc(bc);
}

static inline const char *power_bc_state_name(uint32_t st)
{
    switch ((power_bc_state_t)st) {
    case PM_BC_BOOT:          return "boot";
    case PM_BC_AWAKE:         return "awake";
    case PM_BC_DIM:           return "dim";
    case PM_BC_LS_PREP:       return "ls_prep";
    case PM_BC_LS_SLEEP:      return "ls_slp";
    case PM_BC_LS_WAKE:       return "ls_wake";
    case PM_BC_DS_MANUAL:     return "ds_man";
    case PM_BC_DS_CRIT:       return "ds_crit";
    case PM_BC_DS_DEBUG:      return "ds_dbg";
    case PM_BC_DS_TIMER_REARM:return "ds_tmr";
    case PM_BC_OTA_REBOOT:    return "ota_rbt";
    default:                  return "none";
    }
}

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
