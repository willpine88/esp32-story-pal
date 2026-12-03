/* SPDX-License-Identifier: Apache-2.0
 * Core-1 HTTP Range MP3 streamer + 512 KB PSRAM ring buffer + dr_mp3 decoder. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool audio_player_init(void);

/* Play tts_url (optional) followed seamlessly by story_url (optional).
 * Returns immediately; playback runs asynchronously on Core 1. */
void audio_player_play_sequence(const char *tts_url,
                                const char *story_id,
                                const char *story_url,
                                const char *story_title,
                                bool is_reject_reply);

/* Synchronously stop any running playback and release I2S1 before mic capture or OTA. */
void audio_player_stop_sync(void);
/* Non-blocking stop safe to call from the LVGL UI task (releases speaker & clears active shortly). */
void audio_player_stop_async(void);

void audio_player_pause(void);
void audio_player_resume(void);
void audio_player_toggle_pause(void);
void audio_player_adjust_volume(int delta);
bool audio_player_is_active(void);

/* esp_timer timestamp (us) of the first PCM sample written since the last play_sequence, 0 if none. */
int64_t audio_player_first_audio_us(void);

/* Last playback error code ("" if none) for /debug/display diagnostics. */
void audio_player_get_last_error(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
