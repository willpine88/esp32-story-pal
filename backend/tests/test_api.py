"""End-to-end API tests covering auth, voice turn, Range streaming, OTA, and Parent UI."""

from __future__ import annotations

import hashlib
import struct
from pathlib import Path
from typing import Any

from fastapi.testclient import TestClient

from app.config import AppConfig
from app.main import create_app
from app.models import ParentSettings, StoryInfo


def _make_dummy_wav(duration_samples: int = 8000) -> bytes:
    """Create a valid 16 kHz 16-bit mono PCM WAV buffer."""
    sample_rate = 16000
    channels = 1
    bits = 16
    data_size = duration_samples * channels * (bits // 8)
    header = struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        36 + data_size,
        b"WAVE",
        b"fmt ",
        16,
        1,
        channels,
        sample_rate,
        sample_rate * channels * (bits // 8),
        channels * (bits // 8),
        bits,
        b"data",
        data_size,
    )
    # Speech-like 220 Hz tone so the backend silence gate forwards the clip to the (stub) LLM.
    import math as _math

    pcm = b"".join(
        struct.pack("<h", int(6000 * _math.sin(2 * _math.pi * 220 * i / sample_rate)))
        for i in range(duration_samples)
    )
    return header + pcm


class StubAIClient:
    def __init__(self, response_json: str) -> None:
        self.response_json = response_json

    async def infer_audio_turn(
        self,
        *,
        wav_bytes: bytes,
        system_prompt: str,
        user_instruction: str = "",
    ) -> tuple[str, str]:
        return self.response_json, "gemini-3.1-flash-lite"


class StubYouTube:
    def __init__(self, audio_dir: Path) -> None:
        self.audio_dir = audio_dir
        self.calls: list[str] = []

    async def resolve_story(self, *, query: str, settings: ParentSettings) -> StoryInfo:
        self.calls.append(query)
        mp3 = self.audio_dir / "yt_teststory.mp3"
        mp3.write_bytes(b"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ")
        return StoryInfo(
            id="yt_teststory",
            title="Cổ tích Tấm Cám",
            channel="Kể Chuyện Cổ Tích",
            duration_sec=480,
            audio_url="/api/audio/yt_teststory.mp3",
            cached=False,
            size_bytes=mp3.stat().st_size,
        )


class StubTTS:
    def __init__(self, tts_dir: Path) -> None:
        self.tts_dir = tts_dir

    async def synthesize(self, text: str) -> tuple[str, Path]:
        tts_id = hashlib.sha256(text.encode("utf-8")).hexdigest()[:32]
        mp3 = self.tts_dir / f"{tts_id}.mp3"
        mp3.write_bytes(b"ABCDEFGHIJKLMNOPQRST")
        return tts_id, mp3


def _build_client(
    tmp_path: Path,
    *,
    device_token: str = "secret-device-token",
    ai_json: str = (
        '{"safe": true, "transcript": "Kể chuyện Tấm Cám đi", '
        '"action": "play_story", "story_query": "Tấm Cám", '
        '"sleep_minutes": null, "reply_text": "Thỏ mở chuyện Tấm Cám cho bé nghe nè!"}'
    ),
) -> tuple[TestClient, StubYouTube, Any]:
    cfg = AppConfig(
        device_token=device_token,
        data_dir=tmp_path / "data",
    )
    cfg.ensure_directories()
    stub_ai = StubAIClient(ai_json)
    stub_yt = StubYouTube(cfg.audio_cache_dir)
    stub_tts = StubTTS(cfg.tts_cache_dir)
    app = create_app(
        config=cfg,
        ai_client=stub_ai,  # type: ignore[arg-type]
        youtube_resolver=stub_yt,  # type: ignore[arg-type]
        tts_service=stub_tts,  # type: ignore[arg-type]
    )
    return TestClient(app), stub_yt, app


def test_device_token_auth_enforcement(tmp_path: Path) -> None:
    client, _, app = _build_client(tmp_path, device_token="my-secret-token")

    # Missing token -> 401
    r_missing = client.get("/api/device/config")
    assert r_missing.status_code == 401

    # Wrong token -> 401
    r_wrong = client.get("/api/device/config", headers={"X-Device-Token": "wrong"})
    assert r_wrong.status_code == 401

    # Valid token -> 200
    r_ok = client.get("/api/device/config", headers={"X-Device-Token": "my-secret-token"})
    assert r_ok.status_code == 200
    body = r_ok.json()
    assert body["active_skill"] == "fairy_tale"
    assert body["max_volume"] == 95
    app.state.storage.close()


def test_voice_turn_raw_and_multipart_and_range_streaming(tmp_path: Path) -> None:
    client, stub_yt, app = _build_client(tmp_path, device_token="tok-123")
    wav_data = _make_dummy_wav()

    # Raw audio/wav request
    r_raw = client.post(
        "/api/voice/turn",
        content=wav_data,
        headers={"Content-Type": "audio/wav", "X-Device-Token": "tok-123"},
    )
    assert r_raw.status_code == 200
    payload = r_raw.json()
    assert payload["ok"] is True
    assert payload["safe"] is True
    assert payload["action"] == "play_story"
    assert payload["story"]["id"] == "yt_teststory"
    assert payload["tts_url"].startswith("/api/tts/")
    assert len(stub_yt.calls) == 1

    # Multipart request also works
    r_mp = client.post(
        "/api/voice/turn",
        files={"audio": ("voice.wav", wav_data, "audio/wav")},
        headers={"X-Device-Token": "tok-123"},
    )
    assert r_mp.status_code == 200

    # HTTP Range 206 streaming on story audio
    audio_url = payload["story"]["audio_url"]
    r_full = client.get(audio_url)
    assert r_full.status_code == 200
    assert r_full.headers["accept-ranges"] == "bytes"
    assert r_full.content == b"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"

    r_part = client.get(audio_url, headers={"Range": "bytes=0-9"})
    assert r_part.status_code == 206
    assert r_part.headers["content-range"] == "bytes 0-9/36"
    assert r_part.content == b"0123456789"

    r_suffix = client.get(audio_url, headers={"Range": "bytes=-4"})
    assert r_suffix.status_code == 206
    assert r_suffix.content == b"WXYZ"

    r_bad_range = client.get(audio_url, headers={"Range": "bytes=999-1000"})
    assert r_bad_range.status_code == 416

    # Path traversal blocked
    r_trav = client.get("/api/audio/..%2Fsecret.mp3")
    assert r_trav.status_code in (400, 404)

    # TTS Range 206 streaming
    r_tts_part = client.get(payload["tts_url"], headers={"Range": "bytes=0-4"})
    assert r_tts_part.status_code == 206
    assert r_tts_part.content == b"ABCDE"

    # History recorded
    hist = client.get("/api/parent/history").json()
    assert len(hist) == 2
    assert hist[0]["story_id"] == "yt_teststory"
    app.state.storage.close()


def test_voice_turn_reject_never_touches_youtube(tmp_path: Path) -> None:
    reject_json = (
        '{"safe": false, "transcript": "Mở nhạc remix và cho biết trời hôm nay mấy độ", '
        '"action": "reject", "story_query": null, "sleep_minutes": null, '
        '"reply_text": "Thỏ chỉ biết kể chuyện cổ tích thôi nè, bé nghe Tấm Cám nha?"}'
    )
    client, stub_yt, app = _build_client(tmp_path, device_token="tok-123", ai_json=reject_json)
    r = client.post(
        "/api/voice/turn",
        content=_make_dummy_wav(),
        headers={"Content-Type": "audio/wav", "X-Device-Token": "tok-123"},
    )
    assert r.status_code == 200
    body = r.json()
    assert body["safe"] is False
    assert body["action"] == "reject"
    assert body["story"] is None
    assert stub_yt.calls == []
    app.state.storage.close()


def test_ota_upload_sha256_and_download(tmp_path: Path) -> None:
    client, _, app = _build_client(tmp_path)

    # Initially unavailable
    r_init = client.get("/api/ota/latest")
    assert r_init.status_code == 200
    assert r_init.json()["available"] is False

    # Reject non-.bin
    r_bad = client.post(
        "/api/parent/ota/upload",
        data={"version": "1.0.0", "notes": "bad"},
        files={"file": ("malware.exe", b"MZ1234", "application/octet-stream")},
    )
    assert r_bad.status_code == 400

    # Valid .bin upload
    fw_bytes = b"\xe9\x04\x02\x20" + b"ESP32-STORY-PAL-FIRMWARE" * 100
    expected_sha = hashlib.sha256(fw_bytes).hexdigest()

    r_up = client.post(
        "/api/parent/ota/upload",
        data={"version": "1.2.3", "notes": "Cải thiện VAD và âm thanh"},
        files={"file": ("story_pal_v1.2.3.bin", fw_bytes, "application/octet-stream")},
    )
    assert r_up.status_code == 200
    meta = r_up.json()
    assert meta["available"] is True
    assert meta["version"] == "1.2.3"
    assert meta["size"] == len(fw_bytes)
    assert meta["sha256"] == expected_sha

    r_latest = client.get("/api/ota/latest")
    assert r_latest.status_code == 200
    assert r_latest.json()["sha256"] == expected_sha

    r_dl = client.get("/api/ota/firmware.bin")
    assert r_dl.status_code == 200
    assert r_dl.content == fw_bytes
    assert r_dl.headers["x-content-type-options"] == "nosniff"
    assert "attachment" in r_dl.headers["content-disposition"]
    app.state.storage.close()


def test_parent_ui_and_settings_crud(tmp_path: Path) -> None:
    client, _, app = _build_client(tmp_path)

    r_ui = client.get("/")
    assert r_ui.status_code == 200
    assert "Bé Thỏ Story Pal" in r_ui.text
    assert r_ui.headers["x-frame-options"] == "DENY"
    assert "default-src 'self'" in r_ui.headers["content-security-policy"]

    assert client.get("/static/style.css").status_code == 200
    assert client.get("/static/app.js").status_code == 200
    assert client.get("/static/secret.txt").status_code == 404

    r_upd = client.post(
        "/api/parent/settings",
        json={
            "max_volume": 65,
            "sleep_timer_minutes": 30,
            "strict_allowlist_only": True,
            "blocked_keywords": ["kinh dị", "quái vật"],
        },
    )
    assert r_upd.status_code == 200
    updated = r_upd.json()
    assert updated["max_volume"] == 65
    assert updated["sleep_timer_minutes"] == 30
    assert updated["strict_allowlist_only"] is True
    assert "quái vật" in updated["blocked_keywords"]
    assert updated["slot_morning_start"] == "05:00"
    assert updated["slot_night_start"] == "20:30"

    # Update configurable time-slot boundaries and verify /api/device/config propagates them
    r_slots = client.post(
        "/api/parent/settings",
        json={
            "slot_morning_start": "05:30",
            "slot_noon_start": "11:30",
            "slot_afternoon_start": "14:30",
            "slot_evening_start": "18:15",
            "slot_night_start": "21:00",
        },
    )
    assert r_slots.status_code == 200
    r_cfg = client.get(
        "/api/device/config?fw=0.3.0&mode=sleep&slot=noon&time=12:00",
        headers={"X-Device-Token": "secret-device-token"},
    )
    assert r_cfg.status_code == 200
    cfg_body = r_cfg.json()
    assert cfg_body["slot_morning_start"] == "05:30"
    assert cfg_body["slot_night_start"] == "21:00"

    # Out-of-order slot boundaries are rejected cleanly (400)
    r_bad_slots = client.post(
        "/api/parent/settings",
        json={"slot_evening_start": "21:30", "slot_night_start": "20:30"},
    )
    assert r_bad_slots.status_code == 400
    app.state.storage.close()


def test_next_story_endpoint_never_repeats_excluded(tmp_path: Path) -> None:
    client, _, app = _build_client(tmp_path, device_token="tok-next")
    storage = app.state.storage
    audio_dir = app.state.config.audio_cache_dir

    for sid, title in (("yt_story1", "Tấm Cám"), ("yt_story2", "Thạch Sanh")):
        mp3 = audio_dir / f"{sid}.mp3"
        mp3.write_bytes(b"ID3" + b"\x00" * 256)
        storage.upsert_story(
            story_id=sid,
            youtube_id=sid,
            title=title,
            channel="Kể Chuyện Cổ Tích",
            duration_sec=400,
            query_hint=title,
            file_path=str(mp3),
            size_bytes=mp3.stat().st_size,
        )

    # Unauthorized blocked
    assert client.post("/api/story/next", json={"exclude_id": "yt_story1"}).status_code == 401

    # Excludes yt_story1 -> must return yt_story2
    r1 = client.post(
        "/api/story/next",
        json={"exclude_id": "yt_story1"},
        headers={"X-Device-Token": "tok-next"},
    )
    assert r1.status_code == 200
    d1 = r1.json()
    assert d1["ok"] is True
    assert d1["story"]["id"] == "yt_story2"
    assert d1["tts_url"].startswith("/api/tts/")

    # Excludes yt_story2 -> must return yt_story1
    r2 = client.post(
        "/api/story/next",
        json={"exclude_id": "yt_story2"},
        headers={"X-Device-Token": "tok-next"},
    )
    assert r2.status_code == 200
    assert r2.json()["story"]["id"] == "yt_story1"
    app.state.storage.close()


def test_device_battery_telemetry_and_history(tmp_path: Path) -> None:
    client, _, app = _build_client(tmp_path, device_token="tok-bat")
    headers = {"X-Device-Token": "tok-bat"}

    # Initially no battery telemetry
    r0 = client.get("/api/parent/device/battery")
    assert r0.status_code == 200
    assert r0.json()["current"] is None
    assert r0.json()["history"] == []

    # Device reports discharging battery in GET /api/device/config
    r_cfg = client.get(
        "/api/device/config?fw=0.7.0&mode=idle&bat_present=1&bat_pct=78&bat_mv=3940&bat_chg=0&bat_full=0&bat_usb=0&bat_ma=-185&bat_tte=140",
        headers=headers,
    )
    assert r_cfg.status_code == 200
    cfg_body = r_cfg.json()
    assert cfg_body["low_battery_tts_url"].startswith("/api/tts/")

    # Health and parent battery API reflect latest telemetry + 1 history point
    r_health = client.get("/api/health")
    assert r_health.status_code == 200
    hb = r_health.json()
    assert hb["device_fw"] == "0.7.0"
    assert hb["battery"]["present"] is True
    assert hb["battery"]["percent"] == 78
    assert hb["battery"]["voltage_mv"] == 3940
    assert hb["battery"]["charging"] is False

    # Same state immediately on missions/sync does NOT spam history
    r_sync1 = client.get(
        "/api/device/missions/sync?fw=0.7.0&bat_present=1&bat_pct=78&bat_mv=3938&bat_chg=0&bat_full=0&bat_usb=0&bat_ma=-182",
        headers=headers,
    )
    assert r_sync1.status_code == 200
    b1 = client.get("/api/parent/device/battery").json()
    assert len(b1["history"]) == 1

    # Charging state change immediately appends a history point
    r_sync2 = client.get(
        "/api/device/missions/sync?fw=0.7.0&bat_present=1&bat_pct=79&bat_mv=4060&bat_chg=1&bat_full=0&bat_usb=1&bat_ma=310&bat_ttf=35",
        headers=headers,
    )
    assert r_sync2.status_code == 200
    b2 = client.get("/api/parent/device/battery").json()
    assert b2["current"]["charging"] is True
    assert b2["current"]["usb_present"] is True
    assert b2["current"]["time_to_full_min"] == 35
    assert len(b2["history"]) == 2

    # USB-only (no battery) handled cleanly
    r_sync3 = client.get(
        "/api/device/missions/sync?fw=0.7.0&bat_present=0&bat_chg=0&bat_full=0&bat_usb=1",
        headers=headers,
    )
    assert r_sync3.status_code == 200
    b3 = client.get("/api/parent/device/battery").json()
    assert b3["current"]["present"] is False
    assert b3["current"]["usb_present"] is True
    assert b3["current"]["percent"] is None
    assert len(b3["history"]) == 3

    # Power events (sleep / wake / poweroff) & configurable battery dim/sleep/capacity settings
    r_init_set = client.get("/api/parent/settings")
    assert r_init_set.status_code == 200
    assert r_init_set.json()["battery_capacity_mah"] == 1100

    r_set = client.post(
        "/api/parent/settings",
        json={"battery_dim_minutes": 3, "battery_sleep_minutes": 15, "battery_capacity_mah": 1500},
    )
    assert r_set.status_code == 200
    assert r_set.json()["battery_dim_minutes"] == 3
    assert r_set.json()["battery_sleep_minutes"] == 15
    assert r_set.json()["battery_capacity_mah"] == 1500

    # Reject out-of-range battery capacity (<200 or >10000 mAh)
    assert client.post("/api/parent/settings", json={"battery_capacity_mah": 50}).status_code == 422

    r_cfg2 = client.get(
        "/api/device/config?fw=0.8.2&bat_present=1&bat_pct=90&bat_mv=4050&bat_chg=0&bat_full=0&bat_usb=0&bat_ma=-160&bat_tte=370&bat_rem=990&bat_fcc=1100&bat_dc=1100",
        headers=headers,
    )
    assert r_cfg2.status_code == 200
    assert r_cfg2.json()["battery_dim_minutes"] == 3
    assert r_cfg2.json()["battery_sleep_minutes"] == 15
    assert r_cfg2.json()["battery_capacity_mah"] == 1500

    r_sync_cap = client.get("/api/device/missions/sync?fw=0.8.2", headers=headers)
    assert r_sync_cap.status_code == 200
    assert r_sync_cap.json()["rules"]["battery_capacity_mah"] == 1500

    b_cap = client.get("/api/parent/device/battery").json()
    assert b_cap["current"]["remaining_mah"] == 990
    assert b_cap["current"]["full_charge_mah"] == 1100
    assert b_cap["current"]["design_capacity_mah"] == 1100
    assert b_cap["current"]["time_to_empty_min"] == 370

    r_slp = client.post(
        "/api/device/power_event",
        json={
            "event": "sleep",
            "power_mode": "sleeping",
            "reason": "manual",
            "fw": "0.8.0",
            "bat_present": True,
            "bat_pct": 65,
            "bat_mv": 3860,
            "bat_ma": -140,
        },
        headers=headers,
    )
    assert r_slp.status_code == 200
    r_wake = client.post(
        "/api/device/power_event",
        json={
            "event": "wake",
            "power_mode": "awake",
            "reason": "touch",
            "fw": "0.8.0",
            "bat_present": True,
            "bat_pct": 64,
            "bat_mv": 3855,
            "bat_ma": -135,
            "sleep_duration_sec": 600,
            "sleep_avg_ma": -14,
        },
        headers=headers,
    )
    assert r_wake.status_code == 200
    b4 = client.get("/api/parent/device/battery").json()
    assert b4["current"]["power_mode"] == "awake"
    assert b4["current"]["last_power_event"] == "wake"
    assert b4["current"]["last_sleep_avg_ma"] == -14
    assert len(b4["power_events"]) == 2
    assert b4["power_events"][0]["event"] == "wake"
    assert b4["power_events"][1]["event"] == "sleep"

    boot_reason = "rst=DEEPSLEEP wc=EXT1 prev=ds_man ws=0x1C b=3 seq=2 tc=1"
    r_boot = client.post(
        "/api/device/power_event",
        json={
            "event": "boot",
            "power_mode": "awake",
            "reason": boot_reason,
            "fw": "0.8.8",
            "bat_present": True,
            "bat_pct": 84,
            "bat_mv": 4050,
            "bat_ma": -70,
        },
        headers=headers,
    )
    assert r_boot.status_code == 200
    assert r_boot.json()["event"] == "boot"
    assert r_boot.json()["reason"] == boot_reason
    b5 = client.get("/api/parent/device/battery").json()
    assert b5["current"]["last_power_event"] == "boot"
    assert b5["power_events"][0]["event"] == "boot"
    assert b5["power_events"][0]["reason"] == boot_reason
    app.state.storage.close()
