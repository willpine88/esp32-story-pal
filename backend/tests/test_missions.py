"""Comprehensive tests for Nhiệm vụ của Bé Thỏ (wallet, chores, onboarding, streaks, caps, switching)."""

from __future__ import annotations

import struct
from datetime import datetime, timedelta, timezone
from pathlib import Path

from fastapi.testclient import TestClient

from app.config import AppConfig
from app.main import create_app
from app.missions import MissionService
from app.models import ParentSettings, StoryInfo
from app.storage import Storage


def _make_dummy_wav(duration_samples: int = 8000) -> bytes:
    sample_rate = 16000
    data_size = duration_samples * 2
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
    # Speech-like 220 Hz tone so the backend silence gate forwards the clip to the (stub) LLM.
    import math as _math

    pcm = b"".join(
        struct.pack("<h", int(6000 * _math.sin(2 * _math.pi * 220 * i / sample_rate)))
        for i in range(duration_samples)
    )
    return header + pcm


class FakeClock:
    def __init__(self, start_utc: datetime) -> None:
        self.current = start_utc

    def __call__(self) -> datetime:
        return self.current

    def advance(self, **kwargs: float) -> datetime:
        self.current = self.current + timedelta(**kwargs)
        return self.current


class StubAI:
    def __init__(self, payload: str) -> None:
        self.payload = payload

    async def infer_audio_turn(self, *, wav_bytes: bytes, system_prompt: str, user_instruction: str = "") -> tuple[str, str]:
        return self.payload, "stub-model"


class StubYT:
    def __init__(self, audio_dir: Path) -> None:
        self.audio_dir = audio_dir
        self.calls: list[str] = []

    async def resolve_story(self, *, query: str, settings: ParentSettings) -> StoryInfo:
        self.calls.append(query)
        mp3 = self.audio_dir / "yt_mission_tale.mp3"
        mp3.write_bytes(b"ID3" + b"\x00" * 128)
        return StoryInfo(
            id="yt_mission_tale",
            title="Cổ tích Thạch Sanh",
            channel="Kể Chuyện Cổ Tích",
            duration_sec=420,
            audio_url="/api/audio/yt_mission_tale.mp3",
            cached=True,
            size_bytes=mp3.stat().st_size,
        )


class StubTTS:
    def __init__(self, tts_dir: Path) -> None:
        self.tts_dir = tts_dir

    async def synthesize(self, text: str) -> tuple[str, Path]:
        p = self.tts_dir / "stub_tts.mp3"
        p.write_bytes(b"ID3" + b"\x00" * 64)
        return "stub_tts", p


def _make_app(tmp_path: Path, clock: FakeClock, token: str = "dev-tok"):
    cfg = AppConfig(device_token=token, data_dir=tmp_path / "data", tz_offset_hours=7)
    cfg.ensure_directories()
    storage = Storage(cfg.db_path)
    missions = MissionService(storage, tz_offset_hours=7, clock=clock)
    app = create_app(
        config=cfg,
        ai_client=StubAI(
            '{"safe":true,"transcript":"Kể chuyện Thạch Sanh","action":"play_story",'
            '"story_query":"Thạch Sanh","sleep_minutes":null,"reply_text":"Thỏ mở chuyện nè!"}'
        ),  # type: ignore[arg-type]
        youtube_resolver=StubYT(cfg.audio_cache_dir),  # type: ignore[arg-type]
        tts_service=StubTTS(cfg.tts_cache_dir),  # type: ignore[arg-type]
        mission_service=missions,
        enable_prewarm=False,
    )
    # Reuse the same storage instance inside app so settings & missions share DB state cleanly
    app.state.storage = storage
    return app, missions, storage


def test_onboarding_starts_with_5_carrots_and_no_deductions_for_7_days(tmp_path: Path) -> None:
    # 2026-11-29 10:00 ICT (03:00 UTC)
    clock = FakeClock(datetime(2026, 11, 29, 3, 0, tzinfo=timezone.utc))
    app, missions, storage = _make_app(tmp_path, clock)
    client = TestClient(app)

    overview = client.get("/api/parent/missions/overview").json()
    assert overview["wallet"]["carrots"] == 5
    assert overview["wallet"]["stars"] == 0
    assert overview["wallet"]["onboarding_active"] is True
    assert overview["wallet"]["onboarding_days_left"] == 7
    assert len(overview["tasks"]) == 4

    # Day 0: start eat -> finish -> approve bad -> NO deduction during onboarding
    run = client.post("/api/parent/tasks/start", json={"task_id": "eat"}).json()
    assert run["status"] == "running"
    assert run["duration_sec"] == 30 * 60

    fin = client.post(f"/api/parent/tasks/{run['id']}/finish").json()
    assert fin["status"] == "pending_approval"

    res = client.post(f"/api/parent/tasks/{run['id']}/approve", json={"outcome": "bad"}).json()
    assert res["run"]["status"] == "approved_bad"
    assert res["run"]["carrots_delta"] == 0
    assert res["wallet"]["carrots"] == 5

    # Day 6 (7th day of onboarding): still onboarding (days_left == 1), still no deduction
    clock.advance(days=6)
    w6 = missions.get_wallet()
    assert w6.onboarding_active is True
    assert w6.onboarding_days_left == 1

    # Day 7 (8th day): onboarding finished! Bad approval now deducts -1
    clock.advance(days=1)
    w7 = missions.get_wallet()
    assert w7.onboarding_active is False
    assert w7.onboarding_days_left == 0

    run2 = client.post("/api/parent/tasks/start", json={"task_id": "eat"}).json()
    res2 = client.post(f"/api/parent/tasks/{run2['id']}/approve", json={"outcome": "bad"}).json()
    assert res2["run"]["carrots_delta"] == -1
    assert res2["wallet"]["carrots"] == 4
    assert res2["wallet"]["carrots_deducted_today"] == 1
    storage.close()


def test_penalty_daily_cap_floor_zero_and_brush_zero_penalty(tmp_path: Path) -> None:
    clock = FakeClock(datetime(2026, 11, 29, 3, 0, tzinfo=timezone.utc))
    app, missions, storage = _make_app(tmp_path, clock)
    client = TestClient(app)

    # Move past 7-day onboarding
    clock.advance(days=8)

    # Brush has penalty 0 (only reminder)
    r_brush = client.post("/api/parent/tasks/start", json={"task_id": "brush"}).json()
    assert r_brush["duration_sec"] == 120
    res_b = client.post(f"/api/parent/tasks/{r_brush['id']}/approve", json={"outcome": "bad"}).json()
    assert res_b["run"]["carrots_delta"] == 0
    assert res_b["wallet"]["carrots"] == 5

    # Deduct 1 (eat) -> 4, deduct 1 (tidy) -> 3, third bad (bedtime) hits max 2/day cap -> 0 deducted!
    for tid, expected_delta, expected_wallet in [
        ("eat", -1, 4),
        ("tidy", -1, 3),
        ("bedtime", 0, 3),
    ]:
        r = client.post("/api/parent/tasks/start", json={"task_id": tid}).json()
        out = client.post(f"/api/parent/tasks/{r['id']}/approve", json={"outcome": "bad"}).json()
        assert out["run"]["carrots_delta"] == expected_delta
        assert out["wallet"]["carrots"] == expected_wallet

    # Manual adjustment can never push wallet below 0
    adj = client.post("/api/parent/wallet/adjust", json={"delta": -10, "note": "Reset test"}).json()
    assert adj["carrots"] == 0

    # Next day, penalty on 0-carrot wallet still keeps wallet >= 0
    clock.advance(days=1)
    r_zero = client.post("/api/parent/tasks/start", json={"task_id": "eat"}).json()
    out_z = client.post(f"/api/parent/tasks/{r_zero['id']}/approve", json={"outcome": "bad"}).json()
    assert out_z["run"]["carrots_delta"] == 0
    assert out_z["wallet"]["carrots"] == 0
    storage.close()


def test_three_day_streak_bonus_and_pending_never_auto_changes_after_2h(tmp_path: Path) -> None:
    clock = FakeClock(datetime(2026, 11, 29, 12, 0, tzinfo=timezone.utc))  # 19:00 ICT
    app, missions, storage = _make_app(tmp_path, clock)
    client = TestClient(app)

    # Start bedtime at 19:00 ICT -> slot_night_start is 20:30 ICT -> 90 minutes countdown!
    r_bed = client.post("/api/parent/tasks/start", json={"task_id": "bedtime"}).json()
    assert r_bed["duration_sec"] == 90 * 60

    # Advance 4 hours (past 20:30 + >2 hours after finish!) -> MUST stay pending_approval, carrots unchanged
    clock.advance(hours=4)
    sync = client.get("/api/device/missions/sync", headers={"X-Device-Token": "dev-tok"}).json()
    assert sync["active_run"] is None
    assert len(sync["pending_runs"]) == 1
    assert sync["pending_runs"][0]["id"] == r_bed["id"]
    assert sync["pending_runs"][0]["status"] == "pending_approval"
    assert sync["pending_runs"][0]["pending_minutes"] >= 120
    assert sync["wallet"]["carrots"] == 5

    # Approve Day 1 bedtime next morning -> streak=1, +1 carrot (no bonus yet)
    clock.advance(hours=8)  # next morning
    a1 = client.post(f"/api/parent/tasks/{r_bed['id']}/approve", json={"outcome": "good"}).json()
    assert a1["run"]["carrots_delta"] == 1
    assert a1["run"]["streak_bonus"] == 0
    assert a1["wallet"]["carrots"] == 6

    # Day 2 good -> streak=2, +1 carrot
    r2 = client.post("/api/parent/tasks/start", json={"task_id": "bedtime"}).json()
    a2 = client.post(f"/api/parent/tasks/{r2['id']}/approve", json={"outcome": "good"}).json()
    assert a2["run"]["streak_bonus"] == 0
    assert a2["wallet"]["carrots"] == 7

    # Day 3 good -> streak=3 -> +1 reward +1 streak bonus = +2 carrots!
    clock.advance(days=1)
    r3 = client.post("/api/parent/tasks/start", json={"task_id": "bedtime"}).json()
    a3 = client.post(f"/api/parent/tasks/{r3['id']}/approve", json={"outcome": "good"}).json()
    assert a3["run"]["streak_bonus"] == 1
    assert a3["run"]["carrots_delta"] == 2
    assert a3["wallet"]["carrots"] == 9
    storage.close()


def test_listening_commit_daily_cap_stars_conversion_and_out_of_carrots_blocking(tmp_path: Path) -> None:
    clock = FakeClock(datetime(2026, 11, 29, 3, 0, tzinfo=timezone.utc))
    app, missions, storage = _make_app(tmp_path, clock)
    client = TestClient(app)
    hdrs = {"X-Device-Token": "dev-tok"}

    # Give child 10 carrots so we can test the daily 6-turn cap cleanly
    client.post("/api/parent/wallet/adjust", json={"delta": 5, "note": "Bonus"})
    assert missions.get_wallet().carrots == 10

    # Complete 5 stories -> 4 stars then 5th converts into +1 carrot (stars reset to 0)
    for i in range(4):
        comp = client.post(
            "/api/device/listening/complete",
            json={"story_id": f"s{i}", "story_title": f"Truyện {i}"},
            headers=hdrs,
        ).json()
        assert comp["star_awarded"] is True
        assert comp["carrot_converted"] is False
        assert comp["wallet"]["stars"] == i + 1
    comp5 = client.post(
        "/api/device/listening/complete",
        json={"story_id": "s5", "story_title": "Truyện 5"},
        headers=hdrs,
    ).json()
    assert comp5["carrot_converted"] is True
    assert comp5["wallet"]["stars"] == 0
    assert comp5["wallet"]["carrots"] == 11

    # Commit 6 listening turns -> all 6 succeed (daily cap = 6)
    for i in range(6):
        c = client.post(
            "/api/device/listening/commit",
            json={"story_id": f"st_{i}", "story_title": f"Truyện {i}"},
            headers=hdrs,
        ).json()
        assert c["allowed"] is True
        assert c["wallet"]["turns_used_today"] == i + 1

    # 7th turn blocked by daily_cap even though wallet still has 5 carrots!
    c7 = client.post(
        "/api/device/listening/commit",
        json={"story_id": "st_7", "story_title": "Truyện 7"},
        headers=hdrs,
    ).json()
    assert c7["allowed"] is False
    assert c7["blocked_reason"] == "daily_cap"
    assert c7["wallet"]["carrots"] == 5

    # Voice turn is also blocked by daily_cap
    vt = client.post(
        "/api/voice/turn",
        content=_make_dummy_wav(),
        headers={**hdrs, "Content-Type": "audio/wav"},
    ).json()
    assert vt["blocked_reason"] == "daily_cap"
    assert vt["story"] is None

    # Next day resets turns_used_today; drain wallet to 0 -> blocked by no_carrots
    clock.advance(days=1)
    client.post("/api/parent/wallet/adjust", json={"delta": -5, "note": "Drain"})
    assert missions.get_wallet().carrots == 0
    vt_zero = client.post(
        "/api/voice/turn",
        content=_make_dummy_wav(),
        headers={**hdrs, "Content-Type": "audio/wav"},
    ).json()
    assert vt_zero["blocked_reason"] == "no_carrots"
    assert vt_zero["story"] is None

    # Free preview on /api/story/next still allowed when explicitly requested for an already-paid turn
    mp3 = app.state.config.audio_cache_dir / "yt_cached1.mp3"
    mp3.write_bytes(b"ID3" + b"\x00" * 128)
    storage.upsert_story(
        story_id="yt_cached1",
        youtube_id="yt_cached1",
        title="Tấm Cám",
        channel="Kể Chuyện Cổ Tích",
        duration_sec=400,
        query_hint="Tấm Cám",
        file_path=str(mp3),
        size_bytes=mp3.stat().st_size,
        mark_played=False,
    )
    nxt_blocked = client.post("/api/story/next", json={}, headers=hdrs).json()
    assert nxt_blocked["ok"] is False
    assert nxt_blocked["blocked_reason"] == "no_carrots"

    nxt_preview = client.post(
        "/api/story/next", json={"free_preview": True}, headers=hdrs
    ).json()
    assert nxt_preview["ok"] is True
    assert nxt_preview["story"]["id"] == "yt_cached1"
    storage.close()


def test_configurable_settings_and_device_endpoints_require_token(tmp_path: Path) -> None:
    clock = FakeClock(datetime(2026, 11, 29, 3, 0, tzinfo=timezone.utc))
    app, missions, storage = _make_app(tmp_path, clock)
    client = TestClient(app)

    # Device endpoints reject missing token
    assert client.get("/api/device/missions/sync").status_code == 401
    assert client.post("/api/device/tasks/start", json={"task_id": "eat"}).status_code == 401

    # Default screen_rotation is 90 deg CW
    init_settings = client.get("/api/parent/settings").json()
    assert init_settings["screen_rotation"] == 90
    init_dcfg = client.get("/api/device/config", headers={"X-Device-Token": "dev-tok"}).json()
    assert init_dcfg["screen_rotation"] == 90

    # Invalid screen_rotation is rejected (only 0, 90, 180, 270 allowed)
    bad_rot = client.post("/api/parent/settings", json={"screen_rotation": 45})
    assert bad_rot.status_code == 422

    # Update all configurable numbers via Parent Settings
    upd = client.post(
        "/api/parent/settings",
        json={
            "preview_free_sec": 45,
            "max_previews_per_turn": 4,
            "stars_per_carrot": 3,
            "daily_listening_cap": 8,
            "max_daily_deduction": 1,
            "onboarding_days": 5,
            "onboarding_start_carrots": 6,
            "streak_bonus_days": 4,
            "streak_bonus_carrots": 2,
            "parent_confirm_hold_ms": 0,
            "screen_rotation": 270,
        },
    )
    assert upd.status_code == 200
    data = upd.json()
    assert data["preview_free_sec"] == 45
    assert data["max_previews_per_turn"] == 4
    assert data["stars_per_carrot"] == 3
    assert data["daily_listening_cap"] == 8
    assert data["parent_confirm_hold_ms"] == 0
    assert data["screen_rotation"] == 270

    # Update task definition
    t_upd = client.post(
        "/api/parent/tasks/eat",
        json={"duration_min": 25, "reward_carrots": 2, "penalty_carrots": 1},
    )
    assert t_upd.status_code == 200
    assert t_upd.json()["duration_min"] == 25
    assert t_upd.json()["reward_carrots"] == 2

    # Device config & mission sync reflect updated rules
    dcfg = client.get("/api/device/config", headers={"X-Device-Token": "dev-tok"}).json()
    assert dcfg["preview_free_sec"] == 45
    assert dcfg["stars_per_carrot"] == 3
    assert dcfg["daily_listening_cap"] == 8
    assert dcfg["parent_confirm_hold_ms"] == 0
    assert dcfg["screen_rotation"] == 270

    dsync = client.get("/api/device/missions/sync", headers={"X-Device-Token": "dev-tok"}).json()
    assert dsync["rules"]["parent_confirm_hold_ms"] == 0
    assert dsync["rules"]["screen_rotation"] == 270

    # Verify all 4 valid orientations are accepted
    for angle in (0, 90, 180, 270):
        r = client.post("/api/parent/settings", json={"screen_rotation": angle})
        assert r.status_code == 200
        assert r.json()["screen_rotation"] == angle

    # Device start + approve works end-to-end
    drun = client.post(
        "/api/device/tasks/start",
        json={"task_id": "eat"},
        headers={"X-Device-Token": "dev-tok"},
    ).json()
    assert drun["started_by"] == "device"
    dapp = client.post(
        f"/api/device/tasks/{drun['id']}/approve",
        json={"outcome": "good"},
        headers={"X-Device-Token": "dev-tok"},
    ).json()
    assert dapp["run"]["approved_by"] == "device"
    assert dapp["run"]["carrots_delta"] == 2
    assert dapp["wallet"]["carrots"] == 7

    # Daily/weekly history endpoint aggregates properly
    hist = client.get("/api/parent/missions/history?days=7").json()
    assert len(hist) == 7
    assert hist[0]["tasks_good"] == 1
    assert hist[0]["carrots_earned"] == 2
    storage.close()
