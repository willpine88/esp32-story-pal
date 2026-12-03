/* SPDX-License-Identifier: Apache-2.0
 * ESP32-S3 power manager: Light Sleep (Ngủ), Deep Sleep (Tắt nguồn / critical cutoff),
 * CPU frequency scaling (DFS 240 <-> 80 MHz), Wi-Fi modem sleep, and battery inactivity guard. */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Call once right after bsp_display_start() in app_main():
 * Releases deep-sleep GPIO holds and enforces the critical-battery wake lockout. */
void power_mgr_early_boot_guard(void);

/* Start background power policy & sleep/power-off executor task. */
void power_mgr_start(void);

/* Request hardware Light Sleep (screen/BL/Wi-Fi/PA off, wake on touch INT or BOOT button). */
void power_mgr_request_sleep(const char *reason);

/* Request deepest sleep / Power Off (all peripherals off, wake only on BOOT/PWR button). */
void power_mgr_request_poweroff(const char *reason, bool is_critical);

/* Immediately boost to 240 MHz + WIFI_PS_NONE (e.g. when child taps to talk or plays story). */
void power_mgr_boost_now(void);

#ifdef __cplusplus
}
#endif
