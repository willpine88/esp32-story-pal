/* SPDX-License-Identifier: Apache-2.0
 * Tap-to-Talk + Auto-VAD capture (16 kHz / 16-bit / mono PCM in PSRAM) + voice turn dispatch. */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool ran;
    bool ok;
    int mic_samples;
    int post_ms;
    int prep_ms; /* warm-up health request duration (-1 if none) */
    char action[24];
    char turn_id[16];
    char err[32];
} voice_debug_test_result_t;

bool voice_vad_init(void);

/* Called from UI tap: starts listening (after stopping playback + beep), or stops early if listening. */
void voice_vad_trigger(void);

/* Debug self-test hook: exercises boost -> ES7210 mic open/read/close -> THINKING -> POST /api/voice/turn -> IDLE. */
bool voice_vad_trigger_debug_test(void);
void voice_vad_get_debug_test_result(voice_debug_test_result_t *out);

/* Called from [Chuyen khac] button: switches to another cached story, or falls back to listening. */
void voice_vad_trigger_next_story(void);
void voice_vad_trigger_next_story_ex(bool free_preview);

/* Swipe-right: replay the story heard before the current one (falls back to "next" if none). */
bool voice_vad_has_prev_story(void);
void voice_vad_trigger_prev_story_ex(bool free_preview);

#ifdef __cplusplus
}
#endif
