/* SPDX-License-Identifier: Apache-2.0
 * Pure battery smoothing, charging/USB/no-battery classification, and low/critical warning policy.
 * No ESP-IDF or LVGL dependencies so host unit tests can verify every state transition. */
#pragma once

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include "app_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BATTERY_LOW_ENTER_PCT      20
#define BATTERY_LOW_EXIT_PCT       22
#define BATTERY_CRITICAL_ENTER_PCT 8
#define BATTERY_CRITICAL_EXIT_PCT  10
#define BATTERY_WARN_RESET_PCT     25
#define BATTERY_OTA_MIN_PCT        25
#define BATTERY_BROWNOUT_STOP_PCT  4
#define BATTERY_BROWNOUT_STOP_MV   3350

typedef struct {
    bool gauge_ok;
    bool present;
    bool initialized;
    int raw_percent;           /* 0..100 */
    int voltage_mv;
    int current_ma;
    int average_current_ma;
    int remaining_mah;
    int full_mah;
    int design_mah;
    uint16_t battery_status;   /* BQ27220 0x0A: bit0=DSG, bit3=BATTPRES, bit9=FC */
    int time_to_empty_min;     /* -1 if 0xFFFF / invalid */
    int time_to_full_min;      /* -1 if 0xFFFF / invalid */
    float temperature_c;
    int64_t now_us;
} battery_raw_sample_t;

typedef struct {
    bool seeded;
    float ema_pct;
    int displayed_pct;
    int pending_step_dir;      /* -1, 0, +1 */
    int pending_step_count;
    battery_level_t prev_level;
    bool low_spoken;
    bool critical_saved;
    bool critical_notice_shown;
    battery_state_t state;
} battery_policy_ctx_t;

typedef struct {
    bool should_save_state;
    bool should_speak_low;
    bool should_show_critical_notice;
    bool should_stop_story_brownout;
    bool block_new_stories;
    bool block_ota;
} battery_policy_actions_t;

static inline void battery_policy_init(battery_policy_ctx_t *ctx)
{
    if (!ctx) return;
    ctx->seeded = false;
    ctx->ema_pct = 0.0f;
    ctx->displayed_pct = -1;
    ctx->pending_step_dir = 0;
    ctx->pending_step_count = 0;
    ctx->prev_level = BATTERY_LEVEL_UNKNOWN;
    ctx->low_spoken = false;
    ctx->critical_saved = false;
    ctx->critical_notice_shown = false;
    ctx->state = {};
    ctx->state.level = BATTERY_LEVEL_UNKNOWN;
    ctx->state.percent = -1;
    ctx->state.raw_percent = -1;
    ctx->state.time_to_empty_min = -1;
    ctx->state.time_to_full_min = -1;
}

static inline int battery_policy_clamp_pct(int v)
{
    if (v < 0) return 0;
    if (v > 100) return 100;
    return v;
}

/* Update smoothed state from a fresh BQ27220 poll (or gauge-absent probe result). */
static inline void battery_policy_ingest(battery_policy_ctx_t *ctx, const battery_raw_sample_t *s)
{
    if (!ctx || !s) return;

    if (!s->gauge_ok || !s->present) {
        ctx->seeded = false;
        ctx->displayed_pct = -1;
        ctx->pending_step_dir = 0;
        ctx->pending_step_count = 0;
        ctx->prev_level = BATTERY_LEVEL_NO_BATTERY;
        ctx->low_spoken = false;
        ctx->critical_saved = false;
        ctx->critical_notice_shown = false;

        battery_state_t st = {};
        st.valid = true;
        st.gauge_ok = s->gauge_ok;
        st.present = false;
        st.usb_present = true; /* Running without battery => USB powered */
        st.charging = false;
        st.charge_done = false;
        st.level = BATTERY_LEVEL_NO_BATTERY;
        st.percent = -1;
        st.raw_percent = -1;
        st.voltage_mv = s->voltage_mv;
        st.time_to_empty_min = -1;
        st.time_to_full_min = -1;
        st.updated_us = s->now_us;
        ctx->state = st;
        return;
    }

    if (!s->initialized) {
        /* Gauge is initializing (INITCOMP=0); preserve previous valid reading if any. */
        ctx->state.gauge_ok = true;
        ctx->state.present = true;
        return;
    }

    int raw_pct = battery_policy_clamp_pct(s->raw_percent);

    if (!ctx->seeded) {
        ctx->seeded = true;
        ctx->ema_pct = (float)raw_pct;
        ctx->displayed_pct = raw_pct;
        ctx->pending_step_dir = 0;
        ctx->pending_step_count = 0;
    } else {
        ctx->ema_pct = ctx->ema_pct + 0.40f * ((float)raw_pct - ctx->ema_pct);
        int cand = battery_policy_clamp_pct((int)lroundf(ctx->ema_pct));
        if (raw_pct == 100 && ctx->ema_pct >= 99.2f) cand = 100;
        if (raw_pct == 0 && ctx->ema_pct <= 0.8f) cand = 0;

        int diff = cand - ctx->displayed_pct;
        if (diff == 0) {
            ctx->pending_step_dir = 0;
            ctx->pending_step_count = 0;
        } else if ((diff == 1 || diff == -1) && raw_pct != 0 && raw_pct != 100) {
            int dir = diff > 0 ? 1 : -1;
            if (dir == ctx->pending_step_dir) {
                ctx->pending_step_count++;
            } else {
                ctx->pending_step_dir = dir;
                ctx->pending_step_count = 1;
            }
            if (ctx->pending_step_count >= 2) {
                ctx->displayed_pct = cand;
                ctx->pending_step_dir = 0;
                ctx->pending_step_count = 0;
            }
        } else {
            ctx->displayed_pct = cand;
            ctx->pending_step_dir = 0;
            ctx->pending_step_count = 0;
        }
    }

    bool dsg = (s->battery_status & (1u << 0)) != 0;
    bool fc = (s->battery_status & (1u << 9)) != 0;

    bool pos_curr = (s->average_current_ma > 15) || (s->current_ma > 25 && !dsg);
    bool near_zero_full = (s->average_current_ma >= -15 && s->average_current_ma <= 30 &&
                           s->voltage_mv >= 4080 &&
                           (fc || ctx->displayed_pct >= 98 || raw_pct >= 99));
    bool full_flag = (fc || ctx->displayed_pct >= 100) &&
                     (s->average_current_ma >= -15) &&
                     (!dsg || s->voltage_mv >= 4080);

    bool charging = false;
    bool charge_done = false;
    bool usb_present = false;
    battery_level_t level = BATTERY_LEVEL_NORMAL;

    if (full_flag || near_zero_full) {
        if (pos_curr && s->average_current_ma > 30 && ctx->displayed_pct < 100) {
            charging = true;
            usb_present = true;
            level = BATTERY_LEVEL_CHARGING;
        } else {
            charge_done = true;
            usb_present = true;
            level = BATTERY_LEVEL_FULL;
            if (fc && raw_pct >= 99) {
                ctx->displayed_pct = 100;
                ctx->ema_pct = 100.0f;
            }
        }
    } else if (pos_curr ||
               (!dsg && s->current_ma >= 0 && s->average_current_ma > 0 && s->voltage_mv >= 3900) ||
               (!dsg && s->current_ma >= -5 && s->average_current_ma >= -5 && s->voltage_mv >= 4130)) {
        charging = true;
        usb_present = true;
        level = BATTERY_LEVEL_CHARGING;
    } else {
        bool was_crit = (ctx->prev_level == BATTERY_LEVEL_CRITICAL);
        bool was_low = (ctx->prev_level == BATTERY_LEVEL_LOW || was_crit);
        if (ctx->displayed_pct < BATTERY_CRITICAL_ENTER_PCT ||
            (was_crit && ctx->displayed_pct < BATTERY_CRITICAL_EXIT_PCT)) {
            level = BATTERY_LEVEL_CRITICAL;
        } else if (ctx->displayed_pct < BATTERY_LOW_ENTER_PCT ||
                   (was_low && ctx->displayed_pct < BATTERY_LOW_EXIT_PCT)) {
            level = BATTERY_LEVEL_LOW;
        } else {
            level = BATTERY_LEVEL_NORMAL;
        }
    }

    if (usb_present || charging || charge_done || ctx->displayed_pct >= BATTERY_WARN_RESET_PCT) {
        ctx->low_spoken = false;
        ctx->critical_saved = false;
        ctx->critical_notice_shown = false;
    } else if (level != BATTERY_LEVEL_CRITICAL) {
        ctx->critical_saved = false;
        ctx->critical_notice_shown = false;
    }

    ctx->prev_level = level;

    battery_state_t st = {};
    st.valid = true;
    st.gauge_ok = true;
    st.present = true;
    st.usb_present = usb_present;
    st.charging = charging;
    st.charge_done = charge_done;
    st.level = level;
    st.percent = ctx->displayed_pct;
    st.raw_percent = raw_pct;
    st.voltage_mv = s->voltage_mv;
    st.current_ma = s->current_ma;
    st.average_current_ma = s->average_current_ma;
    st.remaining_mah = s->remaining_mah;
    st.full_mah = s->full_mah;
    st.design_mah = s->design_mah;
    st.time_to_empty_min = (!usb_present && s->time_to_empty_min >= 0 && s->time_to_empty_min < 0xFFFF)
                               ? s->time_to_empty_min
                               : -1;
    st.time_to_full_min = (charging && s->time_to_full_min >= 0 && s->time_to_full_min < 0xFFFF)
                              ? s->time_to_full_min
                              : -1;
    st.temperature_c = s->temperature_c;
    st.updated_us = s->now_us;
    ctx->state = st;
}

/* Evaluate one-shot and continuous protection actions without interrupting stories for normal/low levels. */
static inline battery_policy_actions_t battery_policy_eval_actions(
    battery_policy_ctx_t *ctx,
    app_mode_t cur_mode,
    bool audio_active)
{
    battery_policy_actions_t act = {};
    if (!ctx || !ctx->state.valid || !ctx->state.present) return act;

    const battery_state_t &st = ctx->state;
    bool idle_for_alert = ((cur_mode == APP_MODE_IDLE || cur_mode == APP_MODE_SLEEP) && !audio_active);

    if (!st.usb_present && st.level == BATTERY_LEVEL_CRITICAL) {
        act.block_new_stories = true;
        act.block_ota = true;
        if (!ctx->critical_saved) {
            ctx->critical_saved = true;
            act.should_save_state = true;
        }
        if (!ctx->critical_notice_shown) {
            ctx->critical_notice_shown = true;
            act.should_show_critical_notice = true;
        }
        if (audio_active &&
            (st.percent <= BATTERY_BROWNOUT_STOP_PCT ||
             (st.voltage_mv > 2500 && st.voltage_mv < BATTERY_BROWNOUT_STOP_MV))) {
            act.should_stop_story_brownout = true;
        }
    } else if (!st.usb_present && (st.level == BATTERY_LEVEL_LOW || st.percent < BATTERY_OTA_MIN_PCT)) {
        act.block_ota = true;
    }

    if (!st.usb_present &&
        (st.level == BATTERY_LEVEL_LOW || st.level == BATTERY_LEVEL_CRITICAL) &&
        !ctx->low_spoken && idle_for_alert) {
        ctx->low_spoken = true;
        act.should_speak_low = true;
    }

    return act;
}

static inline const char *battery_level_name(battery_level_t lvl)
{
    switch (lvl) {
    case BATTERY_LEVEL_NO_BATTERY: return "usb";
    case BATTERY_LEVEL_NORMAL:     return "normal";
    case BATTERY_LEVEL_LOW:        return "low";
    case BATTERY_LEVEL_CRITICAL:   return "critical";
    case BATTERY_LEVEL_CHARGING:   return "charging";
    case BATTERY_LEVEL_FULL:       return "full";
    default:                       return "unknown";
    }
}

#ifdef __cplusplus
}
#endif
