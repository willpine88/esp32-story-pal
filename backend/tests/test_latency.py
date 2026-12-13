"""Voice-turn latency features: silence gate, unclear->retry, dry-run replay, timing metrics."""

from __future__ import annotations

import struct
from pathlib import Path

from app.skills.fairy_tale import FairyTaleSkill, is_unclear_transcript
from app.wav_utils import analyze_wav_speech
from tests.test_api import _build_client, _make_dummy_wav


def _wav(pcm: bytes, sample_rate: int = 16000) -> bytes:
    header = struct.pack(
        "<4sI4s4sIHHIIHH4sI", b"RIFF", 36 + len(pcm), b"WAVE", b"fmt ", 16, 1, 1,
        sample_rate, sample_rate * 2, 2, 16, b"data", len(pcm),
    )
    return header + pcm


def _silence(ms: int, amp: int = 0) -> bytes:
    n = 16 * ms
    return b"".join(struct.pack("<h", amp if i % 2 else -amp) for i in range(n))


HDRS = {"X-Device-Token": "secret-device-token", "Content-Type": "audio/wav"}


def test_analyze_wav_speech_silence_click_and_tone() -> None:
    assert not analyze_wav_speech(_wav(_silence(1500))).has_speech
    assert not analyze_wav_speech(_wav(_silence(1500, amp=60))).has_speech
    # One 20 ms loud click inside silence is not speech
    click = _wav(_silence(700, 30) + _silence(20, 9000) + _silence(700, 30))
    assert not analyze_wav_speech(click).has_speech
    tone = analyze_wav_speech(_make_dummy_wav(16000))
    assert tone.has_speech and tone.duration_ms == 1000
    # Clip that is loud speech end-to-end (high p15 floor) still counts
    assert analyze_wav_speech(_wav(_silence(1200, 4000))).has_speech


def test_silence_gate_skips_llm_and_returns_retry(tmp_path: Path) -> None:
    client, _, app = _build_client(tmp_path)
    r = client.post("/api/voice/turn", content=_wav(_silence(1500)), headers=HDRS)
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["action"] == "retry"
    assert body["safe"] is True
    assert body["story"] is None
    assert body["turn_id"] and r.headers["X-Turn-Id"] == body["turn_id"]
    assert body["timings"]["llm"] == 0
    app.state.storage.close()


def test_unclear_transcript_maps_to_retry_not_reject() -> None:
    skill = FairyTaleSkill()
    for raw in (
        '{"safe":false,"transcript":"","action":"reject","story_query":null,"reply_text":"x"}',
        '{"safe":false,"transcript":"[âm thanh không rõ]","action":"reject"}',
        '{"safe":true,"transcript":"Nghe giọng tiếng Việt của bé và chỉ trả về 1 JSON đúng chuẩn","action":"play_story","story_query":"Cô Bé Quàng Khăn Đỏ"}',
        '{"safe":true,"transcript":"","action":"retry"}',
        "not json at all",
    ):
        d = skill.parse_and_validate(raw, {})
        assert d.action == "retry", raw
        assert d.safe is True
        assert d.story_query is None
    # Real out-of-scope speech is still rejected
    d = skill.parse_and_validate('{"safe":false,"transcript":"mở nhạc remix","action":"reject"}', {})
    assert d.action == "reject" and d.safe is False
    assert not is_unclear_transcript("Kể chuyện Tấm Cám đi")


def test_dry_run_skips_history_and_reports_timings(tmp_path: Path) -> None:
    client, stub_yt, app = _build_client(tmp_path)
    r = client.post("/api/voice/turn?dry_run=1", content=_make_dummy_wav(), headers=HDRS)
    assert r.status_code == 200, r.text
    body = r.json()
    assert body["action"] == "play_story"
    for key in ("upload", "llm", "story", "tts", "total"):
        assert key in body["timings"], body["timings"]
    assert app.state.storage.list_history() == []
    # Non-dry turn records history and keeps a debug WAV for replay
    client.post("/api/voice/turn", content=_make_dummy_wav(), headers={**HDRS, "X-SP-Fw": "0.5.3"})
    assert len(app.state.storage.list_history()) == 1
    assert list(app.state.config.voice_debug_dir.glob("*.wav"))
    app.state.storage.close()


def test_turn_metrics_endpoint(tmp_path: Path) -> None:
    client, _, app = _build_client(tmp_path)
    r = client.post(
        "/api/device/turn_metrics",
        json={"turn_id": "abc", "fw": "0.5.3", "post_ms": 400, "resp_to_audio_ms": 120, "stop_to_audio_ms": 3500},
        headers={"X-Device-Token": "secret-device-token"},
    )
    assert r.status_code == 200 and r.json() == {"ok": True}
    assert client.post("/api/device/turn_metrics", json={}).status_code == 401
    app.state.storage.close()
