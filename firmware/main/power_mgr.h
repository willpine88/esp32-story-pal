/* SPDX-License-Identifier: Apache-2.0
 * ESP32-S3 power manager: Light Sleep (Ngủ), Deep Sleep (Tắt nguồn / critical cutoff),
 * CPU frequency scaling (DFS 240 <-> 80 MHz), Wi-Fi modem sleep, and battery inactivity guard. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char reset_reason[16];
    char wake_cause[16];
    char prev_state[16];
    bool rtc_bc_valid;
    uint32_t prev_wake_mask;
    uint32_t boot_count;
    uint32_t sleep_seq;
    uint32_t timer_checks;
    uint32_t last_wake_mask;
    bool in_sleep_cycle;
    char boot_summary[128];
} power_boot_diag_t;

/* Call at the very start of app_main() right after nvs_flash_init() + app_state_init(),
 * BEFORE audio_hw_init() / bsp_display_start():
 * Reads esp_reset_reason + RTC breadcrumbs and handles silent periodic deep-sleep timer
 * checks with zero screen flash before releasing sleep GPIO holds. */
void power_mgr_early_boot_init(void);

/* Call right after power_mgr_early_boot_init() BEFORE audio_hw_init() / bsp_display_start():
 * Releases deep-sleep RTC GPIO holds and returns wake pins to digital GPIO mode. */
void power_mgr_release_sleep_holds(void);

/* Call once right after bsp_display_start() in app_main():
 * Enforces the user-facing critical-battery wake lockout after deep-sleep shutdown. */
void power_mgr_early_boot_guard(void);

/* Start background power policy & sleep/power-off executor task. */
void power_mgr_start(void);

/* Mark intentional OTA reboot in RTC breadcrumbs right before esp_restart(). */
void power_mgr_mark_ota_reboot(void);

/* Request hardware Light Sleep (screen/BL/Wi-Fi/PA off, wake on touch INT, BOOT, or timer).
 * Returns false if a sleep cycle is already in progress or within post-wake debounce. */
bool power_mgr_request_sleep(const char *reason);

/* Request a timed Light Sleep self-test cycle (wakes on timer after wake_sec seconds,
 * clamped to 5..60 s). Returns false if device is busy (playing/listening/OTA/sleeping). */
bool power_mgr_request_sleep_test(int wake_sec);

/* Extended debug sleep test: supports light or deep sleep, optional pre-dim, and double-request check. */
bool power_mgr_request_sleep_test_ex(int wake_sec, bool deep_mode, bool force_dim, bool *second_rejected_out);

/* Request deepest sleep / Power Off (all peripherals off; manual wakes on BOOT, touch INT, or timer).
 * Returns false if already in a power transition. */
bool power_mgr_request_poweroff(const char *reason, bool is_critical);

/* Inspect captured boot/reset diagnostics & live sleep state for /debug/display. */
void power_mgr_get_boot_diag(power_boot_diag_t *out);

/* Immediately boost to 240 MHz + WIFI_PS_NONE (e.g. when child taps to talk or plays story). */
void power_mgr_boost_now(void);

/* Ref-counted active-operation hold (keeps 240 MHz + WIFI_PS_NONE + no auto light sleep
 * across an entire voice capture + HTTP upload so power_mgr_task can never downgrade mid-turn). */
void power_mgr_acquire_active(void);
void power_mgr_release_active(void);

/* Format live esp_pm locks & profiling summary into plain text for /debug/pm. */
size_t power_mgr_format_pm_report(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
