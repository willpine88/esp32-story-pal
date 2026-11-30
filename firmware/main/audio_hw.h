/* SPDX-License-Identifier: Apache-2.0
 * Thread-safe shared I2S1 bus controller for ES8311 speaker + ES7210 mic. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

bool audio_hw_init(void);

/* Acquire ES8311 speaker on I2S1 (mono PCM16). Caller MUST call audio_hw_release_speaker(). */
bool audio_hw_acquire_speaker(uint32_t sample_rate, int volume_pct, uint32_t timeout_ms);
esp_err_t audio_hw_write_pcm(const int16_t *pcm, size_t samples, uint32_t timeout_ms);
void audio_hw_set_speaker_volume(int volume_pct);
void audio_hw_release_speaker(bool drain);

/* Acquire ES7210 mic on I2S1 (mono PCM16, speaker PA muted/off). Caller MUST release. */
bool audio_hw_acquire_mic(uint32_t sample_rate, uint32_t timeout_ms);
esp_err_t audio_hw_read_pcm(int16_t *pcm, size_t samples, size_t *samples_read, uint32_t timeout_ms);
void audio_hw_release_mic(void);

/* Play a short, gentle two-note tap-to-talk beep (acquires and releases I2S1 cleanly). */
void audio_hw_play_beep(int volume_pct);
/* Short soft descending "got it" blip played the instant recording stops (~110 ms). */
void audio_hw_play_ack(int volume_pct);

/* ~30 ms soft UI "tick" for button presses. Non-blocking: runs on a tiny one-shot task and is
 * silently skipped if the speaker is busy (story playing/paused, mic open) or a tick is running. */
void audio_hw_play_tick_async(int volume_pct);

/* Mission sound effects: joyful celebration, gentle encouragement, and task bell chime. */
void audio_hw_play_chime_celebrate(int volume_pct);
void audio_hw_play_chime_encourage(int volume_pct);
void audio_hw_play_chime_bell(int volume_pct);

/* Quick boot self-test: reads ~200 ms from ES7210 at 16 kHz and logs live DC/RMS/peak. */
bool audio_hw_mic_selftest(void);

#ifdef __cplusplus
}
#endif
