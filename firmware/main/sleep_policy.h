/* SPDX-License-Identifier: Apache-2.0
 * Pure C/C++ sleep-timer and face-selection policy (shared between firmware & host tests).
 *
 * Invariants:
 *  1. Any activity blocks APP_MODE_SLEEP and the closed-eyes sleeping face:
 *     story/TTS playing (including paused & inter-chunk buffering), listening/thinking,
 *     active or pending mission tasks, confirm modal, parent screen, reject/result/alert
 *     screens, and OTA in progress.
 *  2. The night time slot (DAY_SLOT_NIGHT) only turns the truly-idle face into
 *     closed-eyes + zZz. During a story at night, the face stays awake and lip-syncing
 *     (softer half-lidded eyes when narrating, never closed-eyes sleep or zZz).
 *  3. sleep_timer_minutes counts ONLY from the moment the device becomes truly idle
 *     (audio stopped and nothing active), resets on any touch/activity, and NEVER fires
 *     mid-story or interrupts playback.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "app_state.h"
#include "time_of_day.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    app_mode_t mode;
    bool audio_active;        /* story or TTS playing, paused, buffering, or queued */
    bool active_task;         /* active mission run */
    bool pending_task;        /* mission run waiting for parent approval */
    bool switch_confirm_open; /* story-switch confirm overlay open */
} sleep_activity_t;

typedef struct {
    app_mode_t next_mode;
    int64_t next_idle_since_us;
    int64_t next_sleep_deadline_us;
    int next_override_minutes;
    bool entered_sleep;
    bool woke_from_sleep;
    bool idle_armed;
    bool idle_reset_by_touch;
} sleep_timer_eval_t;

typedef enum {
    FACE_VISUAL_SLEEPING = 0,     /* Closed eyes + zZz + breathing (ONLY when truly idle/asleep) */
    FACE_VISUAL_IDLE_AWAKE,       /* Awake idle face (day/evening, or idle with pending task) */
    FACE_VISUAL_TALKING_NIGHT,    /* Awake night story/TTS face: soft half eyes + lip-sync */
    FACE_VISUAL_TALKING_DAY,      /* Awake day/paused/modal story/TTS face: open eyes + lip-sync */
    FACE_VISUAL_OTHER_ACTIVE,     /* Listening, thinking, reject, task, parent, OTA, etc. */
} face_visual_kind_t;

static inline bool sleep_policy_is_busy(const sleep_activity_t *act)
{
    if (!act) return false;
    if (act->audio_active) return true;
    if (act->active_task || act->pending_task) return true;
    if (act->switch_confirm_open) return true;

    switch (act->mode) {
    case APP_MODE_IDLE:
    case APP_MODE_SLEEP:
        return false;
    default:
        /* APP_MODE_LISTENING, APP_MODE_THINKING, APP_MODE_PLAYING, APP_MODE_REJECT,
         * APP_MODE_OTA, APP_MODE_TASK_ACTIVE, APP_MODE_TASK_PENDING,
         * APP_MODE_TASK_RESULT, APP_MODE_NO_CARROTS, APP_MODE_PARENT_HOME */
        return true;
    }
}

static inline sleep_timer_eval_t sleep_policy_eval_timer(const sleep_activity_t *act,
                                                         int64_t now_us,
                                                         int64_t idle_since_us,
                                                         int64_t last_touch_us,
                                                         int cfg_sleep_minutes,
                                                         int override_minutes)
{
    sleep_timer_eval_t out = {};
    if (!act) {
        out.next_mode = APP_MODE_IDLE;
        return out;
    }

    out.next_mode = act->mode;
    out.next_override_minutes = override_minutes > 0 ? override_minutes : 0;

    bool busy = sleep_policy_is_busy(act);
    if (busy) {
        /* Any activity clears the idle countdown and strictly blocks entering SLEEP. */
        out.next_idle_since_us = 0;
        out.next_sleep_deadline_us = 0;
        if (act->mode == APP_MODE_SLEEP) {
            /* Defense-in-depth: never remain in APP_MODE_SLEEP while active work exists. */
            out.woke_from_sleep = true;
            if (act->audio_active) {
                out.next_mode = APP_MODE_PLAYING;
            } else if (act->active_task) {
                out.next_mode = APP_MODE_TASK_ACTIVE;
            } else if (act->pending_task) {
                out.next_mode = APP_MODE_TASK_PENDING;
            } else {
                out.next_mode = APP_MODE_IDLE;
            }
        }
        return out;
    }

    if (act->mode == APP_MODE_SLEEP) {
        /* Already sleeping and nothing active. */
        out.next_idle_since_us = 0;
        out.next_sleep_deadline_us = 0;
        out.next_override_minutes = 0;
        return out;
    }

    /* Truly idle (APP_MODE_IDLE and !busy): count from idle start or latest touch. */
    int eff_min = (override_minutes > 0) ? override_minutes : cfg_sleep_minutes;
    int64_t base_us = idle_since_us;
    if (base_us <= 0) {
        base_us = (last_touch_us > now_us) ? last_touch_us : now_us;
        out.idle_armed = true;
    } else if (last_touch_us > base_us) {
        base_us = last_touch_us;
        out.idle_reset_by_touch = true;
    }
    out.next_idle_since_us = base_us;

    if (eff_min <= 0) {
        out.next_sleep_deadline_us = 0;
        return out;
    }

    int64_t deadline = base_us + (int64_t)eff_min * 60LL * 1000000LL;
    if (now_us >= deadline) {
        out.next_mode = APP_MODE_SLEEP;
        out.next_idle_since_us = 0;
        out.next_sleep_deadline_us = 0;
        out.next_override_minutes = 0;
        out.entered_sleep = true;
    } else {
        out.next_sleep_deadline_us = deadline;
    }
    return out;
}

static inline face_visual_kind_t sleep_policy_select_face(const sleep_activity_t *act,
                                                          day_slot_t slot,
                                                          bool play_paused)
{
    if (!act) return FACE_VISUAL_IDLE_AWAKE;

    bool busy = sleep_policy_is_busy(act);
    if (busy) {
        if (act->mode == APP_MODE_PLAYING ||
            ((act->mode == APP_MODE_IDLE || act->mode == APP_MODE_SLEEP) && act->audio_active)) {
            /* Story or TTS playback: always awake & lip-syncing, never closed-eyes sleep. */
            if (slot == DAY_SLOT_NIGHT && !play_paused && !act->switch_confirm_open) {
                return FACE_VISUAL_TALKING_NIGHT;
            }
            return FACE_VISUAL_TALKING_DAY;
        }
        if (act->mode == APP_MODE_IDLE || act->mode == APP_MODE_SLEEP) {
            /* Busy due to pending/active task or modal while mode is idle/sleep. */
            return FACE_VISUAL_IDLE_AWAKE;
        }
        return FACE_VISUAL_OTHER_ACTIVE;
    }

    /* Truly idle or asleep (nothing happening). */
    if (act->mode == APP_MODE_SLEEP) {
        return FACE_VISUAL_SLEEPING;
    }
    if (act->mode == APP_MODE_IDLE && slot == DAY_SLOT_NIGHT) {
        /* Night slot applies closed-eyes + zZz ONLY when truly idle. */
        return FACE_VISUAL_SLEEPING;
    }
    return FACE_VISUAL_IDLE_AWAKE;
}

#ifdef __cplusplus
}
#endif
