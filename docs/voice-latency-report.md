# Voice-command latency report (2026-11-30)

Backend **v1.2.0** (dev, Docker) · Firmware **v0.5.3** (Wi-Fi OTA, device checked in as `fw=0.5.3`) · commit `1f405e4`

## Where the time went (before)

| Source | Finding |
|---|---|
| Backend history since 11-29 | 133 voice turns, median backend total **3360 ms**. **59/133 (44%) were unclear/empty audio**. They all got the out-of-scope reply `7f9291546466694d90eeb73bf192db37.mp3` = "Thỏ chỉ biết kể chuyện cổ tích thôi nè, bé muốn nghe Tấm Cám hay Thạch Sanh?", so the child had to say it again (each retry costs another 5–8 s). |
| Why audio was empty | Tapping the face while LISTENING forced a "manual stop" that **always uploaded ≥0.4 s, even pure silence**. Kids touch the face a lot (it has touch-follow eyes). Backend logs show silence-only uploads (no "Trimmed" line, 37–112 KB) next to the empty transcripts. A one-frame click could also start "speech" early. |
| 12 s recordings (384044 B) | The VAD threshold was fixed after 160 ms of calibration. If ambient noise rose later (fan/TV/story echo), or a noise burst false-started speech, silence was never detected → recording ran to the 12 s cap. Reproduced offline: the old VAD never stops on "noisy" clips. |
| Gemini (3.1-flash-lite via cli-proxy) | Replay median **2.85 s** (n=22). Text-only round-trip through the proxy is 0.7–1.4 s, so the floor is the proxy/Google round-trip. No reasoning tokens. `reasoning_effort`, 3.5-flash-lite and 3-flash were not faster; 3.8-flash-tiered was slower (it thinks). |
| edge-tts 7.3.1 | **~50% of calls failed** (2.7 s each, NoAudioReceived). An uncached TTS failure raised an exception and **500'd the whole turn**. 7.4.1: 10/10 OK. |
| Story/TTS cache hits | ~18 ms story lookup, 0 ms TTS on cache hit. Only uncached stories (YouTube download, 10–16 s) are slow. |

## Before → after (medians)

| Stage | Before | After | How measured |
|---|---|---|---|
| End of speech → recording stops (normal) | 960 ms | **720 ms** (≥0.8 s phrases), 960 ms for short words | VAD port, 11 clips × 3 scenarios |
| End of speech → stop (noise rises after calibration) | **never stops → 12 s cap** | **760 ms** | same sim |
| Tap / silence clip | uploaded → ~3 s LLM → wrong "out of scope" reply → child repeats | **cancelled on device, 0 network**; if it still reaches the backend: **2 ms** silence gate → "Thỏ chưa nghe rõ…" + auto re-listen | sim + replay |
| Upload size | 99–384 KB untrimmed | lead/tail trimmed on device (≈30–50% smaller, per backend trim stats) | — |
| Backend LLM | 2852 ms | 2615 ms (same model; the difference is noise) | replay, n=39 |
| Backend total (speech clips) | 3360 ms (real history) | **2629 ms** (replay) | replay_voice.py, dry_run |
| "To lên" | rejected | volume_up | replay |
| Uncached TTS failure | HTTP 500, turn lost | turn succeeds (empty tts_url → story/idle) | test |
| Perceived feedback | silent thinking face for ~3–4 s | **instant "got it" chime** while the upload runs | — |

The device-side numbers from real turns (POST time, response → first audio, VAD stop → first audio) are now logged on every turn. None are in yet because nobody has spoken to the device since the OTA. Read them with:
`ssh dev 'docker logs esp32-story-pal-backend 2>&1 | grep app.turn'` → `turn id=… total upload llm story tts … dev_cap dev_speech dev_stop dev_vad` plus `turn_device id=… post resp_to_audio stop_to_audio`.

## Changes
- **Backend:** a per-turn timing line; `/api/device/turn_metrics`; `turn_id` in the response; a silence gate before the LLM; a new `retry` action for unclear, echoed or unparseable output; prompt mapping for control phrases and wolf tales; `dry_run=1` plus `scripts/replay_voice.py` (no history or wallet writes); the last 20 device WAVs kept in `/data/cache/voice_debug` for replay (`VOICE_DEBUG_KEEP`); edge-tts ≥7.4.1; TTS failures no longer fail the turn. 46 tests pass.
- **Firmware:** speech starts after 3 frames; a single loud frame no longer resets the silence count; the noise floor adapts; false starts are discarded; utterances are capped at 7 s; the end pause is 700 ms once ≥800 ms of speech is captured; a manual stop with no voice energy cancels locally; lead and tail silence are trimmed before upload; an async ack chime plays; the mic reopens once after a "retry"; turn telemetry is sent.

## Not done / next
- The LLM round-trip (~2.5 s) is now the biggest fixed cost. Options: stream the upload while recording, or use a direct Gemini API key instead of the proxy (the text-only proxy floor alone is 0.7–1.4 s).
- Uncached stories still wait 10–16 s for the YouTube download. Next step: a spoken "Thỏ đi tìm truyện nhé" when the story isn't cached, plus progressive playback.
- Every HTTP request from the device opens a new TCP connection (story audio uses 32 KB Range requests). Fine on LAN, but keep-alive would help.
- Real-device after-numbers: collect them from the `app.turn` logs after a few real turns.
