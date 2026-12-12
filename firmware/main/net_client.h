/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool ok;
    bool safe;
    char mood[24];
    char transcript[160];
    char action[24];
    char reply_text[200];
    char tts_url[128];
    bool has_story;
    char story_id[48];
    char story_title[160];
    char story_audio_url[128];
    int story_duration_sec;
    int sleep_minutes;
    int volume_delta;
    char blocked_reason[16];
    char turn_id[16];
} voice_turn_result_t;

/* Device-side capture stats sent as X-SP-* headers so backend logs one correlated timing line. */
typedef struct {
    uint32_t capture_ms;
    uint32_t speech_ms;
    const char *stop_reason;
    float floor_rms;
    float thr;
    float max_rms;
    uint32_t raw_bytes;
} voice_capture_meta_t;

typedef struct {
    bool available;
    char version[48];
    char notes[160];
    char sha256[72];
    int size;
    char download_url[128];
} ota_latest_info_t;

typedef enum {
    NET_WIFI_PS_NONE = 0,
    NET_WIFI_PS_MIN = 1,
    NET_WIFI_PS_MAX = 2,
} net_wifi_ps_mode_t;

void net_client_start(void);
bool net_client_is_wifi_ready(void);
/* Block up to timeout_ms for Wi-Fi + IP (false at once while suspended for sleep). */
bool net_client_wait_wifi_ready(int timeout_ms);
/* Call at listen start: forces WIFI_PS_NONE, waits for the link and opens a keep-alive
 * connection to the backend in the background so the voice POST starts on a warm link. */
void net_client_voice_prepare(void);
/* Duration of the last warm-up health request (ms), -1 if none yet. */
int net_client_last_voice_prep_ms(void);
void net_client_suspend_for_sleep(void);
void net_client_resume_from_sleep(void);
bool net_client_set_modem_sleep(bool enable);
bool net_client_set_wifi_ps(net_wifi_ps_mode_t mode);
bool net_client_post_power_event(const char *event, const char *power_mode,
                                 const char *reason, int sleep_duration_sec,
                                 int sleep_avg_ma);

/* Build full http://<resolved-host>:<port><path> URL into out_buf. */
void net_client_build_url(const char *path, char *out_buf, size_t cap);

/* Append &bat_present=...&bat_pct=... query parameters when battery state is valid. */
void net_client_append_battery_query(char *path_buf, size_t cap);

/* Shared authenticated JSON GET/POST helpers for device APIs (uses PSRAM-safe caller buffers). */
bool net_client_get_json(const char *path, int timeout_ms, char *out_buf, size_t out_cap, int *status_out);
bool net_client_post_json(const char *path, const char *json_body, int timeout_ms,
                          char *out_buf, size_t out_cap, int *status_out);

/* Fetch GET /api/device/config; on first success cancels OTA rollback! */
bool net_client_fetch_config(void);

/* POST /api/voice/turn with raw audio/wav (42s timeout for cold YouTube fetch). */
bool net_client_post_voice_turn(const uint8_t *wav_buf, size_t wav_len, bool free_preview,
                                voice_turn_result_t *out);
bool net_client_post_voice_turn_ex(const uint8_t *wav_buf, size_t wav_len, bool free_preview,
                                   const voice_capture_meta_t *meta, voice_turn_result_t *out);

/* Request next different fairy tale via POST /api/story/next (never repeats exclude_id). */
bool net_client_post_next_story(const char *exclude_id, bool free_preview, voice_turn_result_t *out);

/* Fetch GET /api/ota/latest metadata. */
bool net_client_fetch_ota_latest(ota_latest_info_t *out);

#ifdef __cplusplus
}
#endif
