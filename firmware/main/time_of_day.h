/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "assets/bunny_sprites.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DAY_SLOT_UNKNOWN = 0,
    DAY_SLOT_MORNING,    /* 05:00 - 10:59 (default) */
    DAY_SLOT_NOON,       /* 11:00 - 13:59 (default) */
    DAY_SLOT_AFTERNOON,  /* 14:00 - 17:59 (default) */
    DAY_SLOT_EVENING,    /* 18:00 - 20:29 (default) */
    DAY_SLOT_NIGHT,      /* 20:30 - 04:59 (default) */
} day_slot_t;

typedef struct {
    uint16_t morning_min;    /* minutes since midnight, e.g. 05:00 = 300 */
    uint16_t noon_min;       /* e.g. 11:00 = 660 */
    uint16_t afternoon_min;  /* e.g. 14:00 = 840 */
    uint16_t evening_min;    /* e.g. 18:00 = 1080 */
    uint16_t night_min;      /* e.g. 20:30 = 1230 */
} day_slot_config_t;

typedef struct {
    day_slot_t slot;
    const char *key;
    const char *vn_label;
    const char *headline;
    const char *sleep_subtitle;
    const char *idle_subtitle;
    bunny_state_t sleep_bunny_state;
    bunny_state_t idle_bunny_state;
    bool is_sleeping_anim;
    int sleep_brightness;
    uint32_t bg_hex;
    uint32_t ring_hex;
} day_slot_info_t;

/* Initialize POSIX timezone (default ICT-7 / Asia/Ho_Chi_Minh). */
void time_of_day_init(void);

/* Start SNTP synchronization (safe to call once Wi-Fi gets an IP). */
void time_of_day_start_sntp(void);

/* Fallback sync from backend HTTP Date header (e.g. "Sun, 29 Nov 2026 04:32:58 GMT").
 * Applies immediately when SNTP has not synced yet. Returns true if parsed. */
bool time_of_day_sync_from_http_date(const char *http_date);

/* Returns true once wall-clock time has been synced via SNTP or HTTP Date. */
bool time_of_day_is_synced(void);

/* Read current local hour (0-23) and minute (0-59). Returns false if time unknown. */
bool time_of_day_get_local_hm(int *hour_out, int *min_out);

/* Parse "HH:MM" into minutes since midnight (0..1439); returns -1 on invalid input. */
int day_slot_parse_hhmm(const char *str);

/* Return true if boundaries are strictly ascending within 0..1439. */
bool day_slot_config_is_valid(const day_slot_config_t *cfg);

/* Populate day_slot_config_t from Kconfig defaults (validated). */
void day_slot_config_defaults(day_slot_config_t *out);

/* Classify (hour, minute) using slot boundaries. */
day_slot_t time_of_day_classify(int hour, int minute, const day_slot_config_t *cfg);

/* Return current day_slot_t (DAY_SLOT_UNKNOWN if time not synced yet) and optional HH:MM. */
day_slot_t time_of_day_current_slot(const day_slot_config_t *cfg, int *hour_out, int *min_out);

/* Return static UI metadata for a day_slot_t. */
const day_slot_info_t *time_of_day_slot_info(day_slot_t slot);

#ifdef __cplusplus
}
#endif
