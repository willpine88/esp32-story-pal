"""Unit tests for Item 9 speed optimizations: progressive streaming, WAV trim, TTS cache/parallel, AI client, VAD default."""

from __future__ import annotations

import asyncio
import math
import os
import struct
import threading
import time
from pathlib import Path
from typing import Any

import httpx
from fastapi.testclient import TestClient

from app.ai_client import AIClient
from app.config import AppConfig
from app.main import CURATED_FAIRY_TALES, create_app
from app.models import ParentSettings, StoryInfo
from app.skills import FairyTaleSkill, SkillDecision, SkillDependencies
from app.storage import Storage
from app.streaming import ProgressiveMediaState
from app.tts import (
    STANDARD_ACTION_REPLIES,
    TTSService,
    build_prewarm_phrases,
    format_play_story_reply,
    format_sleep_timer_reply,
)
from app.wav_utils import trim_wav_silence
from app.youtube import _is_allowed_media_url


def _make_pcm16_wav_with_silence(
    *,
    lead_ms: int = 500,
    speech_ms: int = 800,
    tail_ms: int = 1200,
    sample_rate: int = 16000,
    amplitude: int = 8000,
) -> bytes:
    """Create a 16 kHz mono 16-bit PCM WAV with leading/trailing silence around a 440 Hz tone."""
    lead_n = (sample_rate * lead_ms) // 1000
    speech_n = (sample_rate * speech_ms) // 1000
    tail_n = (sample_rate * tail_ms) // 1000

    samples: list[int] = [0] * lead_n
    for i in range(speech_n):
        val = int(amplitude * math.sin(2.0 * math.pi * 440.0 * i / sample_rate))
        samples.append(val)
    samples.extend([0] * tail_n)

    pcm = struct.pack(f"<{len(samples)}h", *samples)
    data_size = len(pcm)
    header = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + data_size,
        b"WAVE",
        b"fmt ",
        16,
        1,
        1,
        sample_rate,
        sample_rate * 2,
        2,
        16,
        b"data",
        data_size,
    )
    return header + pcm


def _wav_duration_ms(wav_bytes: bytes) -> int:
    assert wav_bytes[:4] == b"RIFF" and wav_bytes[8:12] == b"WAVE"
    sample_rate = struct.unpack_from("<I", wav_bytes, 24)[0]
    data_size = struct.unpack_from("<I", wav_bytes, 40)[0]
    assert len(wav_bytes) == 44 + data_size
    frames = data_size // 2
    return (frames * 1000) // sample_rate


def test_trim_wav_silence_trims_and_preserves_150ms_padding() -> None:
    raw = _make_pcm16_wav_with_silence(lead_ms=500, speech_ms=800, tail_ms=1200)
    assert _wav_duration_ms(raw) == 2500

    trimmed = trim_wav_silence(raw, pad_ms=150)
    dur_ms = _wav_duration_ms(trimmed)
    # Expected ~ 150ms + 800ms + 150ms = ~1100ms (with 20ms frame quantization tolerance)
    assert 1040 <= dur_ms <= 1220, f"Unexpected trimmed duration: {dur_ms} ms"
    assert len(trimmed) < len(raw) * 0.6


def test_trim_wav_silence_keeps_all_silence_and_invalid_untouched() -> None:
    silent = _make_pcm16_wav_with_silence(lead_ms=1000, speech_ms=0, tail_ms=1000, amplitude=0)
    assert trim_wav_silence(silent, pad_ms=150) == silent

    short = _make_pcm16_wav_with_silence(lead_ms=50, speech_ms=200, tail_ms=50)
    assert trim_wav_silence(short, pad_ms=150) == short

    garbage = b"NOT_A_WAV_FILE"
    assert trim_wav_silence(garbage, pad_ms=150) == garbage


def test_progressive_streaming_part_to_final_and_esp32_range_compat(tmp_path: Path) -> None:
    """Progressive .part stream serves HTTP 200 chunked (ESP32 v0.2.0 compatible) and yields 100% bytes across rename."""
    cfg = AppConfig(device_token="tok-prog", data_dir=tmp_path / "data")
    cfg.ensure_directories()
    app = create_app(config=cfg, enable_prewarm=False)
    client = TestClient(app)

    story_id = "yt_progtest01"
    part_path = cfg.audio_cache_dir / f"{story_id}.mp3.part"
    final_path = cfg.audio_cache_dir / f"{story_id}.mp3"

    chunk1 = b"ID3" + (b"A" * 24573)  # 24 KB initial chunk
    chunk2 = b"B" * 32768            # 32 KB middle chunk
    chunk3 = b"C" * 19000            # 19 KB tail chunk before rename
    expected_full = chunk1 + chunk2 + chunk3

    # Write initial 24 KB to .part and register active job
    part_path.write_bytes(chunk1)
    job = ProgressiveMediaState(story_id=story_id, part_path=part_path, final_path=final_path)
    app.state.youtube._active_jobs[story_id] = job

    def _background_writer() -> None:
        time.sleep(0.08)
        with part_path.open("ab") as fh:
            fh.write(chunk2)
            fh.flush()
        time.sleep(0.08)
        with part_path.open("ab") as fh:
            fh.write(chunk3)
            fh.flush()
        # Atomic rename .part -> .mp3 while reader is streaming
        for _ in range(10):
            try:
                os.replace(str(part_path), str(final_path))
                break
            except PermissionError:
                time.sleep(0.02)
        job.done = True
        app.state.youtube._active_jobs.pop(story_id, None)

    writer_thread = threading.Thread(target=_background_writer, daemon=True)
    writer_thread.start()

    # ESP32 v0.2.0 sends Range: bytes=0-32767 on its first GET request!
    resp = client.get(
        f"/api/audio/{story_id}.mp3",
        headers={"Range": "bytes=0-32767"},
    )
    writer_thread.join(timeout=5.0)

    assert resp.status_code == 200
    assert "content-length" not in resp.headers
    assert "content-range" not in resp.headers
    assert resp.content == expected_full

    # Once finalized as .mp3, subsequent Range requests MUST return HTTP 206 Partial Content!
    r206 = client.get(
        f"/api/audio/{story_id}.mp3",
        headers={"Range": "bytes=0-32767"},
    )
    assert r206.status_code == 206
    assert r206.headers["content-range"] == f"bytes 0-32767/{len(expected_full)}"
    assert r206.headers["content-length"] == "32768"
    assert r206.content == expected_full[:32768]

    app.state.storage.close()


def test_tts_standardization_and_parallel_asyncio_gather(tmp_path: Path) -> None:
    """play_story runs YouTube + TTS concurrently via asyncio.gather, and repeated actions normalize for 0ms cache hits."""
    skill = FairyTaleSkill()

    # Two slightly different LLM wordings for the same action MUST canonicalize identically!
    d1 = skill.parse_and_validate(
        '{"safe":true,"transcript":"Kể Tấm Cám","action":"play_story","story_query":"Tấm Cám","sleep_minutes":null,"reply_text":"Thỏ kể ngay Tấm Cám nha!"}'
    )
    d2 = skill.parse_and_validate(
        '{"safe":true,"transcript":"Kể Tấm Cám","action":"play_story","story_query":"Tấm Cám","sleep_minutes":null,"reply_text":"Để Thỏ mở truyện Tấm Cám liền nè!"}'
    )
    assert d1.reply_text == d2.reply_text == format_play_story_reply("Tấm Cám")

    for act in ("pause", "resume", "next", "volume_up", "volume_down"):
        dec = skill.parse_and_validate(
            f'{{"safe":true,"transcript":"ok","action":"{act}","story_query":null,"sleep_minutes":null,"reply_text":"Biến thể bất kỳ"}}'
        )
        assert dec.reply_text == STANDARD_ACTION_REPLIES[act]

    d_sleep = skill.parse_and_validate(
        '{"safe":true,"transcript":"hẹn 15 phút","action":"sleep_timer","story_query":null,"sleep_minutes":15,"reply_text":"Ok 15p"}'
    )
    assert d_sleep.reply_text == format_sleep_timer_reply(15)

    d_rej = skill.parse_and_validate(
        '{"safe":false,"transcript":"mở nhạc remix","action":"reject","story_query":null,"sleep_minutes":null,"reply_text":"Không được đâu"}'
    )
    assert d_rej.safe is False
    assert d_rej.action == "reject"
    assert d_rej.reply_text == STANDARD_ACTION_REPLIES["reject"]

    # Verify parallel execution with asyncio.gather
    class SlowYouTube:
        async def resolve_story(self, *, query: str, settings: ParentSettings) -> StoryInfo:
            await asyncio.sleep(0.18)
            return StoryInfo(
                id="yt_parallel1",
                title="Sự tích cây khế",
                channel="Cổ Tích Việt Nam",
                duration_sec=420,
                audio_url="/api/audio/yt_parallel1.mp3",
                cached=False,
                size_bytes=24576,
            )

    class SlowTTS:
        def __init__(self) -> None:
            self.calls: list[str] = []

        async def synthesize(self, text: str) -> tuple[str, Path]:
            self.calls.append(text)
            await asyncio.sleep(0.18)
            p = tmp_path / "tts.mp3"
            p.write_bytes(b"ID3fake")
            return "tts_par_01", p

    storage = Storage(tmp_path / "par.db")
    slow_tts = SlowTTS()
    deps = SkillDependencies(
        storage=storage,
        youtube=SlowYouTube(),  # type: ignore[arg-type]
        tts=slow_tts,  # type: ignore[arg-type]
        settings=ParentSettings(),
    )
    decision = SkillDecision(
        safe=True,
        transcript="Kể chuyện cây khế",
        action="play_story",
        story_query="Cây Khế",
        reply_text=format_play_story_reply("Cây Khế"),
    )

    t0 = time.perf_counter()
    res = asyncio.run(skill.execute(decision, deps))
    elapsed = time.perf_counter() - t0

    assert res.story is not None and res.story.id == "yt_parallel1"
    assert res.tts_url == "/api/tts/tts_par_01.mp3"
    # Sequential would be >= 0.36s; parallel should complete well under 0.30s
    assert elapsed < 0.31, f"Expected parallel execution (<0.31s), took {elapsed:.3f}s"
    storage.close()


def test_tts_prewarm_skips_already_cached_and_warms_missing(tmp_path: Path) -> None:
    tts = TTSService(tmp_path / "tts_cache")
    phrases = build_prewarm_phrases(CURATED_FAIRY_TALES)
    assert STANDARD_ACTION_REPLIES["next"] in phrases
    assert format_play_story_reply("Tấm Cám") in phrases

    # Pre-seed first phrase on disk
    first_id = tts.compute_id(phrases[0])
    (tmp_path / "tts_cache" / f"{first_id}.mp3").write_bytes(b"ID3cached")

    synthesized: list[str] = []

    async def fake_synthesize(text: str) -> tuple[str, Path]:
        synthesized.append(text)
        tid = tts.compute_id(text)
        p = tmp_path / "tts_cache" / f"{tid}.mp3"
        p.write_bytes(b"ID3new")
        return tid, p

    tts.synthesize = fake_synthesize  # type: ignore[method-assign]
    subset = phrases[:4]
    warmed = asyncio.run(tts.prewarm(subset, concurrency=2))

    assert warmed == 3
    assert phrases[0] not in synthesized
    assert set(synthesized) == set(subset[1:])


def test_ai_client_reuses_persistent_client_trims_wav_and_sets_params() -> None:
    captured_payloads: list[dict[str, Any]] = []

    def handler(request: httpx.Request) -> httpx.Response:
        import json

        captured_payloads.append(json.loads(request.content.decode("utf-8")))
        return httpx.Response(
            200,
            json={
                "choices": [
                    {
                        "message": {
                            "content": '{"safe":true,"transcript":"Tấm Cám","action":"play_story","story_query":"Tấm Cám","sleep_minutes":null,"reply_text":"OK"}'
                        }
                    }
                ]
            },
        )

    ai = AIClient(
        base_url="http://127.0.0.1:8317/v1",
        api_key="test-key",
        primary_model="gemini-3.1-flash-lite",
    )
    ai._client = httpx.AsyncClient(transport=httpx.MockTransport(handler))

    raw_wav = _make_pcm16_wav_with_silence(lead_ms=600, speech_ms=700, tail_ms=1200)

    async def _run_two() -> tuple[httpx.AsyncClient, httpx.AsyncClient]:
        await ai.infer_audio_turn(wav_bytes=raw_wav, system_prompt="sys")
        c1 = ai._get_client()
        await ai.infer_audio_turn(wav_bytes=raw_wav, system_prompt="sys")
        c2 = ai._get_client()
        await ai.aclose()
        return c1, c2

    c1, c2 = asyncio.run(_run_two())
    assert c1 is c2
    assert len(captured_payloads) == 2

    body = captured_payloads[0]
    assert body["temperature"] == 0.0
    assert body["max_tokens"] == 140
    sent_b64 = body["messages"][1]["content"][1]["input_audio"]["data"]
    import base64

    sent_wav = base64.b64decode(sent_b64)
    assert len(sent_wav) < len(raw_wav) * 0.6


def test_default_vad_silence_ms_is_950_and_media_url_ssrf_guard(tmp_path: Path) -> None:
    storage = Storage(tmp_path / "vad.db")
    assert storage.get_settings().vad_silence_ms == 950
    storage.close()

    assert _is_allowed_media_url("https://rr3---sn-abc123.googlevideo.com/videoplayback?id=1") is True
    assert _is_allowed_media_url("http://rr3---sn-abc123.googlevideo.com/videoplayback") is False
    assert _is_allowed_media_url("file:///etc/passwd") is False
    assert _is_allowed_media_url("https://127.0.0.1:8317/v1") is False
    assert _is_allowed_media_url("https://evil.example.com/audio.mp3") is False
