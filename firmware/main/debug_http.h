/* SPDX-License-Identifier: Apache-2.0
 * Token-authenticated device HTTP debug server for display/touch wake diagnostics
 * and automated Light Sleep -> Wake verification. */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Start the lightweight HTTP server on port 80 (idempotent; call from a normal task stack). */
void debug_http_start(void);

/* Stop the HTTP server cleanly before suspending Wi-Fi for Light/Deep Sleep. */
void debug_http_stop(void);

#ifdef __cplusplus
}
#endif
