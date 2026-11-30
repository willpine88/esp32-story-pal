/* SPDX-License-Identifier: Apache-2.0
 * Tap-to-Talk + Auto-VAD capture (16 kHz / 16-bit / mono PCM in PSRAM) + voice turn dispatch. */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool voice_vad_init(void);

/* Called from UI tap: starts listening (after stopping playback + beep), or stops early if listening. */
void voice_vad_trigger(void);

/* Called from [Chuyen khac] button: switches to another cached story, or falls back to listening. */
void voice_vad_trigger_next_story(void);
void voice_vad_trigger_next_story_ex(bool free_preview);

/* Swipe-right: replay the story heard before the current one (falls back to "next" if none). */
bool voice_vad_has_prev_story(void);
void voice_vad_trigger_prev_story_ex(bool free_preview);

#ifdef __cplusplus
}
#endif
