# Local voice deployment verification — 2026-12-12

Deployed to dev's existing Docker backend, port 8420. Recognition uses
`CohereLabs/cohere-transcribe-2.0`, full model, bfloat16 on RTX 3060 12 GB.
Transformers 5.27.1, Torch 2.15.0, Python 3.12.14. Model snapshot:
`e317dfd3fbb332e2478a9d8f6672a5a73731ce6b`.

## Verification

- 116 tests pass locally and in a disposable container using the deployed image.
  The existing FastAPI/httpx TestClient deprecation warning remains.
- Backend image built successfully; health reports the actual local model.
- ASR health: language `vi`, 4,137 MiB CUDA allocation; `nvidia-smi` reports
  4,766 MiB total GPU use after warmup/inference, out of 12,288 MiB.
- ASR binds only `127.0.0.1:8421`; backend retains host networking.
- Systemd user service `story-pal-asr` is enabled; `Linger=yes` permits boot
  startup. Serving sets Hugging Face/Transformers offline mode. No sudo used.
- Backend restart preserved ASR PID 2661456. Forced ASR SIGKILL triggered
  systemd restart to PID 2668086; health returned in 10.02 seconds and
  `NRestarts=1`. A complete replay after both checks succeeded.
- Existing wallet enforcement, action schema, safety validation, cached story
  resolution and YouTube search/download remain in the existing execution path.
- Only `fairy_tale` is registered. All prompt actions are represented, including
  sleep timers and volume. Missions had no Gemini voice actions; their existing
  separate HTTP workflows remain. Rules use retry instead of open conversation.

## Real recording replay

20 archived device WAVs from December 9–10 replayed through the deployed API
with `dry_run=1`: **20 HTTP 200**, nine `play_story`, eleven `retry`.
All upload measurements below are 0 ms because replay runs on the host through
the container; they do not measure ESP32 Wi-Fi upload latency.

| Cohere transcript | Action / selected story | Upload ms | STT ms | Total ms |
|---|---|---:|---:|---:|
| Sữa tết cây bú sữa | play_story / Cây Vú Sữa | 0 | 112 | 150 |
| Cửa chỉnh sửa tất cả vú sữa | play_story / Cây Vú Sữa | 0 | 152 | 187 |
| Cách cây vú sữa | play_story / Cây Vú Sữa | 0 | 112 | 138 |
| Cái ớt chị sửa tới cây vú sữa | play_story / Cây Vú Sữa | 0 | 158 | 192 |
| Kể chuyện cô béo ăn khăn đỏ | play_story / Cô Bé Quàng Khăn Đỏ | 0 | 136 | 165 |
| Sự tích trầu câu | play_story / Trầu Cau | 0 | 105 | 130 |
| Sự tích trầu câu | play_story / Trầu Cau | 0 | 105 | 129 |
| Sự tích trầu câu | play_story / Trầu Cau | 0 | 100 | 124 |
| Sự tích trầu cao | play_story / Trầu Cau | 0 | 100 | 126 |

Successful story replay total range: 124–192 ms with warm reply/audio caches.
The eleven unmatched clips returned the friendly retry with total 85–200 ms;
their response transcripts are cleared by the existing retry validator.

These are recognizer/rule outputs, not a human-scored accuracy benchmark.
Several old Gemini metadata transcripts disagree strongly with Cohere, and
some clips remain unrecognized. Original model-generated transcripts are not
ground truth. Fresh physical-device utterances with known intent are still
required to assess child-speech accuracy and complete device verification.
Device health at verification reports firmware 0.8.8, sleeping; no firmware
changes were made.

## Limits and recovery

An earlier replay was interrupted by starting the restart check before its
slow TTS stage ended; the full 20-clip run above was repeated after recovery.
Cold reply synthesis reached 16.6–24.7 seconds on initial cache misses.
Existing Edge TTS and YouTube still access external services on cache misses;
STT and intent inference have no external/proxy dependency. This change does
not implement a new offline speech synthesizer or eliminate YouTube access.

Roll back voice providers by setting `STT_ENGINE=gemini` and
`INTENT_ENGINE=gemini`, then recreating the backend. Upstream Google is still
disabled, so that does not restore working recognition until its account is
repaired. Private pre-deployment environment backup is on dev at
`~/.local/share/story-pal-asr/backend.env.before-local`; source backup is
`~/.local/share/story-pal-backend-before-local-voice.tar`. Neither is committed.
