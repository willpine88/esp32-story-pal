---
title: Local Vietnamese voice recognition
status: in-progress
priority: P1
effort: medium
branch: pineerr/story-pal-v1
tags: [voice, backend, deployment]
created: 2026-12-12
---

# Local Vietnamese voice recognition

Outcome: replace the failing Gemini voice dependency with the full, resident
Cohere Transcribe 2 model on dev and deterministic Vietnamese intent rules.

Constraints: no sudo, no firmware changes, loopback host service, existing UTF-8
voice response/actions, wallet enforcement and YouTube safety remain intact.
Gemini remains an explicitly selectable provider. No new voice mission API.

Acceptance: Vietnamese phrasing tests; replay actual device WAVs with actions and
upload/STT/total timings; GPU footprint; recovery after backend restart and ASR
process termination; report the limits of live-device verification.

## Phases

1. [x] Inspect prompt, skills, cache matching and host capabilities.
2. [x] Add resident ASR, STT client, provider settings and rule parser.
3. [x] Test existing contracts and new rules; review all changed boundaries.
4. [x] Deploy on dev, replay recordings, exercise restart recovery.
5. [ ] Capture fresh physical-device voice turns and validate intended actions.
6. [x] Commit implementation and record automated [verification evidence](reports/verification.md).

Review: host networking permits loopback-only serving; linger is enabled so a
systemd user service provides boot and crash recovery. Rules feed the existing
skill validator/executor, retaining guardrails and response contracts. Only the
fairy-tale skill is registered; missions are separate explicit HTTP operations.

Risk/rollback: GPU/runtime incompatibility is checked before backend deployment.
Set STT_ENGINE=gemini and INTENT_ENGINE=gemini to restore the old provider, though
the upstream account is currently disabled. Keep current .env and data private.
