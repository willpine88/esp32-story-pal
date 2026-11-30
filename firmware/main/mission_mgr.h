/* SPDX-License-Identifier: Apache-2.0
 * Mission, wallet, countdown timer, parent approval, and story-switch coordinator. */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MISSION_CHIME_BELL = 0,
    MISSION_CHIME_CELEBRATE,
    MISSION_CHIME_ENCOURAGE,
} mission_chime_t;

void mission_mgr_start(void);

/* Async commands safe to call from LVGL UI callbacks (never block on network). */
void mission_mgr_start_task(const char *task_id);
void mission_mgr_finish_active_task(void);
void mission_mgr_cancel_active_task(void);
void mission_mgr_approve_pending(const char *outcome);
void mission_mgr_adjust_wallet(int delta);
void mission_mgr_commit_turn(const char *story_id, const char *story_title, bool is_switch);
void mission_mgr_complete_story(const char *story_id, const char *story_title);
void mission_mgr_play_chime(mission_chime_t kind);

/* Story-switch rules (30s free preview, max 3/turn, confirm prompt after 30s). */
void mission_mgr_request_next_story(void);
/* Same rules as next, but replays the previously heard story (swipe right). */
void mission_mgr_request_prev_story(void);
void mission_mgr_confirm_switch_yes(void);
void mission_mgr_confirm_switch_no(void);

/* Check if child can start listening from IDLE; opens NO_CARROTS screen if blocked. */
bool mission_mgr_can_start_story_from_idle(void);

#ifdef __cplusplus
}
#endif
