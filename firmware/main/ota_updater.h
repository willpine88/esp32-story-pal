/* SPDX-License-Identifier: Apache-2.0
 * Dual-OTA Wi-Fi firmware updater with streaming SHA-256 verification. */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void ota_updater_init(void);

/* Trigger an immediate check (e.g. from hidden Parent Menu, shows toast if up-to-date). */
void ota_updater_check_now(void);

/* Trigger an immediate silent check (e.g. on wake from Light Sleep, no toast if up-to-date). */
void ota_updater_check_silent(void);

#ifdef __cplusplus
}
#endif
