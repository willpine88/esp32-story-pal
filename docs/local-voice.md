# Local Vietnamese voice on dev

Voice recognition uses the full `CohereLabs/cohere-transcribe-2.0` model and
Vietnamese rules by default. Model reference:
[Cohere model card](https://huggingface.co/CohereLabs/cohere-transcribe-2.0).
The full model remains resident on dev's GPU. No voice recognition/intent call
goes to cli-proxy-api. Existing cached replies, story playback, wallet checks,
parent filters and safe YouTube search/download remain in use. Existing Edge
TTS for uncached replies and YouTube downloads still require their services;
the recognition and intent pipeline itself is offline.

## Provision the host

Install `uv` for the host user, then run `bash backend/asr/install.sh`. It creates
a Python 3.12 environment under `~/.local/share/story-pal-asr`, installs the
CUDA PyTorch/Transformers runtime, downloads the model once, and enables a
systemd user service. Serving uses offline model-cache access. No sudo or
NVIDIA Docker runtime is needed when user lingering is already enabled.
The installer prints the one required owner command if lingering is absent.

The service runs one worker on `127.0.0.1:8421`, with restart-on-failure and
boot persistence through systemd user lingering. The backend's existing
`network_mode: host` can reach it; do not publish the ASR port publicly.
Input is PCM16 WAV, 16 kHz mono, up to 30 seconds. Requests are serialized for
GPU inference, and bounded by server concurrency and the backend timeout.

```sh
systemctl --user status story-pal-asr
journalctl --user -u story-pal-asr -n 40
curl -fsS http://127.0.0.1:8421/health
```

## Backend settings and rollback

Use the settings in [the environment template](../backend/.env.example):
`STT_ENGINE=cohere_local`, `INTENT_ENGINE=rules`, `STT_BASE_URL` pointing to the
loopback ASR, and `STT_TIMEOUT_SEC`. Rebuild/recreate the backend using its
existing Compose deployment. ASR is independent of backend container restarts.
An unavailable ASR returns HTTP 502 and logs `stt_error`; it never falls back to
the disabled external proxy. Unknown speech gets the existing friendly retry.

### Cloud transcription: `gemini_transcribe`

Set `STT_ENGINE=gemini_transcribe` (with `INTENT_ENGINE=rules`) and
`GEMINI_API_KEY` in `backend/.env`, then recreate the backend. Each turn sends
the silence-trimmed WAV inline (base64, no file upload) to the official Gemini
Interactions API (`POST /v1beta/interactions`, model `gemini-transcribe-1`,
`language_codes=["vi-VN"]`, verbatim mode). Cached story titles, query hints and
command words go in as `custom_vocabulary`. If the call fails or takes longer
than `GEMINI_STT_TIMEOUT_SEC` (6 s), the same audio goes to the local Cohere ASR.
The same Vietnamese rules then pick the intent. Without a key the backend logs
a warning and stays on Cohere. `/api/health` shows `stt_engine` (configured) and
`stt_last_engine` (`cohere_local(fallback)` after a fallback). The turn log's
`model=` field and the `turn id=… stt engine=… stt_ms=…` line record the engine
and latency per turn. `scripts/compare_stt.py` runs both engines on the same
clips.

To restore Gemini later, set **both** `STT_ENGINE=gemini` and
`INTENT_ENGINE=gemini`, configure the retained `AI_*` settings, and recreate
the backend. `STT_ENGINE=gemini_transcribe` with `INTENT_ENGINE=rules` is also allowed. Other engine combinations fail at startup.

Rules cover named stories (accent-insensitive aliases, fuzzy title/series and
query hints), random/new/other stories, pause/stop, resume, volume and sleep
timers. Unknown explicit story requests retain the transcript as the existing
safe resolver's query. The registered Gemini prompt supported only `fairy_tale`;
there are no missing mission voice actions to map. Mission/task operations
continue through their existing device and parent APIs. Rules do not generate
free-form conversational responses.

## Verify

Run `cd backend && pytest -q`. Replay existing device WAVs using
`scripts/replay_voice.py ... --base http://127.0.0.1:8420`, with `DEVICE_TOKEN`
loaded from the private environment. The API's `timings.stt` and per-turn log's
`stt_ms` measure local recognition; `upload`, `intent`, `story`, `tts`, and
`total` retain the other stages. `dry_run=1` skips history/debug/wallet writes
but still resolves stories and can populate caches, as before.
