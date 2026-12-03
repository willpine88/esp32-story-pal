/* SPDX-License-Identifier: Apache-2.0
 * ESP32-S3 power manager: Light Sleep (Ngủ), Deep Sleep (Tắt nguồn / critical cutoff),
 * CPU frequency scaling (DFS 240 <-> 80 MHz), Wi-Fi modem sleep, and battery inactivity guard. */
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Call at the very start of app_main() BEFORE audio_hw_init() / bsp_display_start():
 * Releases deep-sleep RTC GPIO holds so display, touch, and audio pins initialize cleanly. */
void power_mgr_release_sleep_holds(void);

/* Call once right after bsp_display_start() in app_main():
 * Enforces the critical-battery wake lockout after deep-sleep shutdown. */
void power_mgr_early_boot_guard(void);

/* Start background power policy & sleep/power-off executor task. */
void power_mgr_start(void);

/* Request hardware Light Sleep (screen/BL/Wi-Fi/PA off, wake on touch INT or BOOT button). */
void power_mgr_request_sleep(const char *reason);

/* Request a timed Light Sleep self-test cycle (wakes on timer after wake_sec seconds,
 * clamped to 5..60 s). Returns false if device is busy (playing/listening/OTA). */
bool power_mgr_request_sleep_test(int wake_sec);

/* Request deepest sleep / Power Off (all peripherals off, wake only on BOOT/PWR button). */
void power_mgr_request_poweroff(const char *reason, bool is_critical);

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
