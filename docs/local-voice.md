# Voice recognition on dev

Bé Thỏ transcribes voice commands with Google's `gemini-transcribe-1` and then
picks the action with Vietnamese rules. As of backend v1.5.0 this is the only
speech-to-text engine. The local Cohere ASR has been removed from the backend,
and its host service is stopped and disabled.

## How a turn works

1. The device uploads a short PCM16 WAV.
2. The silence gate answers silent or tap-only clips with the retry reply
   straight away, without calling Gemini.
3. The backend trims silence and sends the WAV inline (base64, no file upload)
   to the Gemini Interactions API: `POST /v1beta/interactions`, model
   `gemini-transcribe-1`, `language_codes=["vi-VN"]`, verbatim mode. Cached
   story titles, their query hints and common command words go in as
   `custom_vocabulary`.
4. The rules in `app/intent_rules.py` turn the transcript into an action.

If Gemini returns an error, or takes longer than `GEMINI_STT_TIMEOUT_SEC` (6 s),
the turn is not failed and nothing else is tried. The transcript is treated as
empty, so the device gets the normal "say it again" retry reply. Without
`GEMINI_API_KEY` the backend still starts, but every voice turn gets the retry
reply, and `/api/health` shows `stt_engine: "gemini_transcribe (no key)"`.

Measured on dev (20 saved device clips, 2 rounds): Gemini's median
transcription time is about 3.1 s (p90 3.7 s). The network round trip is about
50 ms, so nearly all of that is Google's processing time.

## Settings

In `backend/.env` (see [the template](../backend/.env.example)):

- `STT_ENGINE=gemini_transcribe` and `INTENT_ENGINE=rules` (the defaults).
- `GEMINI_API_KEY`: a Google AI Studio key. Never commit it or print it.
- `GEMINI_STT_MODEL` (default `gemini-transcribe-1`),
  `GEMINI_STT_TIMEOUT_SEC` (default `6`), `GEMINI_STT_LANGUAGES` (default
  `vi-VN`).

The only other combination is `STT_ENGINE=gemini` with `INTENT_ENGINE=gemini`,
the legacy audio LLM through `AI_*` settings. Any other combination, including
the old `cohere_local`, fails at startup.

## Monitoring

- `/api/health` shows `model`, `stt_engine` and `stt_last_status` (`ok` or
  `error: …` for the most recent transcription).
- Each turn logs `turn id=… stt engine=gemini_transcribe stt_ms=… status=…`.
  The `turn` line carries `model=gemini_transcribe/rules`, or
  `model=gemini_transcribe/error` when transcription failed.
- `scripts/replay_voice.py` replays saved WAVs with `dry_run=1` and prints stage
  timings.

Rules cover named stories (accent-insensitive aliases, fuzzy title/series and
query hints), random/new/other stories, pause/stop, resume, volume and sleep
timers. Unknown explicit story requests keep the transcript as the safe
resolver's query. Rules do not generate free-form conversational replies.

## Restoring the local Cohere ASR

The host service is disabled but kept: its venv under
`~/.local/share/story-pal-asr`, the downloaded model cache and the files in
`backend/asr/` are untouched. To bring it back:

1. Start the service again:
   `systemctl --user enable --now story-pal-asr`. Check it with
   `curl -fsS http://127.0.0.1:8421/health`. It holds GPU memory while running.
2. Restore the backend client: check out backend v1.4.5 (commit `aa7b09a`),
   which has `STT_ENGINE=cohere_local` and a Gemini-with-Cohere-fallback mode,
   or bring back `app/stt_client.py` from that commit.
3. Set `STT_ENGINE` accordingly and recreate the backend.

To provision the service on a new host, run `bash backend/asr/install.sh`. It
creates the Python 3.12 venv, installs the CUDA runtime, downloads
`CohereLabs/cohere-transcribe-2.0` once and installs the systemd user unit.
