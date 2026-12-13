/* SPDX-License-Identifier: Apache-2.0
 * BQ27220 battery monitor task (shared I2C bus 0x55, 15s polling, smoothing, low/critical actions). */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start background BQ27220 polling task (call after bsp_display_start so shared I2C bus is ready). */
void battery_mgr_start(void);

/* True when a battery is attached, discharging, and critically low (<8%) -> block new story starts. */
bool battery_mgr_is_critical(void);

/* True when safe to flash Wi-Fi OTA (USB/charging, no battery, or >=25% SoC). */
bool battery_mgr_is_safe_for_ota(void);

#ifdef __cplusplus
}
#endif
