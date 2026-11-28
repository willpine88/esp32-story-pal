"""Unit tests for smart non-repeating story selection and title/series normalization."""

from __future__ import annotations

import random
from pathlib import Path

from fastapi.testclient import TestClient

from app.config import AppConfig
from app.main import create_app
from app.models import CachedStoryItem
from app.story_selector import (
    extract_story_series_key,
    format_announcement_title,
    normalize_story_title,
    select_next_story,
)
from tests.test_api import StubAIClient, StubTTS, StubYouTube


def _make_item(
    sid: str,
    title: str,
    *,
    play_count: int = 0,
    last_played_at: str | None = None,
) -> CachedStoryItem:
    return CachedStoryItem(
        id=sid,
        youtube_id=sid.removeprefix("yt_"),
        title=title,
        channel="KONDOSAN Vietnamese - Truyện cổ tích",
        duration_sec=600,
        query_hint=title,
        size_bytes=2048,
        audio_url=f"/api/audio/{sid}.mp3",
        created_at="2026-11-28T12:00:00+00:00",
        last_played_at=last_played_at,
        play_count=play_count,
    )


def test_title_and_series_normalization_groups_wolf_and_duplicates() -> None:
    # Exact/near duplicates of the base story map to the same normalized title
    t1 = "Chó sói và bảy chú dê con | KONDOSAN Vietnamese - Truyện cổ tích việt nam"
    t2 = "Sói và bảy chú dê con (Wolf and Seven Little Goats) | KONDOSAN Vietnamese"
    t3 = "Sói và bảy chú dê con (Wolf and 7 Little Goats) | Hoạt hình"
    assert normalize_story_title(t1) == normalize_story_title(t2) == normalize_story_title(t3)

    # All episodes of the same series share one canonical series key
    ep1 = "Sói và bảy chú dê con - Chuyến phiêu lưu đến thành phố Dubai | KONDOSAN Vietnamese"
    ep2 = "Chó sói và bảy chú dê con - Câu chuyện ở Công trường xây dựng | KONDOSAN Vietnamese"
    assert extract_story_series_key(t1) == extract_story_series_key(ep1) == extract_story_series_key(ep2)

    # Distinct tales keep distinct series keys
    assert extract_story_series_key("Cô bé quàng khăn đỏ | KONDOSAN") != extract_story_series_key(
        "Cô bé Lọ Lem (MỚI) | KONDOSAN"
    )
    assert extract_story_series_key("Cô bé Lọ Lem (MỚI) | KONDOSAN") == extract_story_series_key(
        "Lọ Lem - Trường Học Công Chúa | KONDOSAN"
    )


def test_format_announcement_title_is_clean_and_distinguishable() -> None:
    assert (
        format_announcement_title(
            "Truyện cổ tích Việt Nam - THÁNH GIÓNG - Truyện cổ tích - Phim hoạt hình"
        )
        == "THÁNH GIÓNG"
    )
    assert (
        format_announcement_title(
            "Sói và bảy chú dê con - Chuyến phiêu lưu đến thành phố Dubai | KONDOSAN Vietnamese"
        )
        == "Sói và bảy chú dê con - Chuyến phiêu lưu đến thành phố Dubai"
    )
    assert (
        format_announcement_title(
            "Bạch Tuyết và Bảy Chú Lùn (MỚI) (Snow White) | KONDOSAN Vietnamese"
        )
        == "Bạch Tuyết và Bảy Chú Lùn"
    )


def test_select_next_story_prevents_series_dominance_and_duplicate_titles() -> None:
    # Simulate the real-world dev catalog: 20 Wolf & 7 Goats episodes + 14 distinct fairy tales
    wolf_eps = [
        _make_item(f"yt_wolf_{i:02d}", f"Sói và bảy chú dê con - Tập phiêu lưu {i} | KONDOSAN")
        for i in range(20)
    ]
    other_titles = [
        "Tấm Cám | Kể Bé Nghe",
        "Thánh Gióng | Cổ Tích",
        "Cô bé quàng khăn đỏ | KONDOSAN",
        "Ba Chú Heo Con | KONDOSAN",
        "Rùa và Thỏ | KONDOSAN",
        "Vịt con xấu xí | KONDOSAN",
        "Nàng Tiên Cá | KONDOSAN",
        "Nữ Hoàng Tuyết | KONDOSAN",
        "Hansel và Gretel | KONDOSAN",
        "Peter Pan | KONDOSAN",
        "Rapunzel | KONDOSAN",
        "Cô bé Lọ Lem | KONDOSAN",
        "Sư Tử và Chuột | KONDOSAN",
        "Bạch Tuyết Và Bảy Chú Lùn | KONDOSAN",
    ]
    others = [_make_item(f"yt_other_{i:02d}", title) for i, title in enumerate(other_titles)]
    catalog = wolf_eps + others
    by_id = {c.id: c for c in catalog}

    rng = random.Random(42)
    history: list[tuple[str, str]] = []
    picked_ids: list[str] = []
    picked_series: list[str] = []
    last_id = ""

    for step in range(15):
        chosen = select_next_story(
            catalog,
            exclude_id=last_id,
            recent_history=history,
            all_stories_by_id=by_id,
            rng=rng,
        )
        assert chosen is not None
        # Never repeat any story within the 15-turn window (total=34 -> id_window=15)
        assert chosen.id not in picked_ids
        picked_ids.append(chosen.id)
        skey = extract_story_series_key(chosen.title)
        picked_series.append(skey)
        # Update play_count + history as the API does
        chosen.play_count += 1
        chosen.last_played_at = f"2026-11-28T14:00:{step:02d}+00:00"
        history.insert(0, (chosen.id, chosen.title))
        last_id = chosen.id

    # Wolf series must NEVER appear back-to-back and respects series cooldown (15 series -> window=7)
    wolf_key = extract_story_series_key(wolf_eps[0].title)
    wolf_indices = [idx for idx, sk in enumerate(picked_series) if sk == wolf_key]
    assert len(wolf_indices) <= 3
    for a, b in zip(wolf_indices, wolf_indices[1:]):
        assert b - a >= 7, f"Wolf series repeated too soon at indices {a} and {b}"


def test_next_story_api_15_consecutive_calls_no_repeats(tmp_path: Path) -> None:
    cfg = AppConfig(device_token="tok-seq", data_dir=tmp_path / "data")
    cfg.ensure_directories()
    app = create_app(
        config=cfg,
        ai_client=StubAIClient('{"safe":true,"transcript":"","action":"next","reply_text":"OK"}'),  # type: ignore[arg-type]
        youtube_resolver=StubYouTube(cfg.audio_cache_dir),  # type: ignore[arg-type]
        tts_service=StubTTS(cfg.tts_cache_dir),  # type: ignore[arg-type]
    )
    client = TestClient(app)
    storage = app.state.storage
    audio_dir = cfg.audio_cache_dir

    # Seed 32 stories: 16 Wolf episodes + 16 distinct fairy tales (all play_count=0)
    seed_specs: list[tuple[str, str]] = [
        (f"yt_w{i:02d}", f"Sói và bảy chú dê con - Chuyến phiêu lưu {i} | KONDOSAN")
        for i in range(16)
    ] + [
        ("yt_s01", "Tấm Cám | Kể Bé Nghe"),
        ("yt_s02", "Thạch Sanh | Kể Chuyện Cổ Tích"),
        ("yt_s03", "Sơn Tinh Thủy Tinh | Cổ Tích Việt Nam"),
        ("yt_s04", "Cây Tre Trăm Đốt | Cổ Tích Việt Nam"),
        ("yt_s05", "Ăn Khế Trả Vàng | Cổ Tích Việt Nam"),
        ("yt_s06", "Cô Bé Quàng Khăn Đỏ | KONDOSAN"),
        ("yt_s07", "Sọ Dừa | Cổ Tích Việt Nam"),
        ("yt_s08", "Thánh Gióng | Cổ Tích Việt Nam"),
        ("yt_s09", "Sự Tích Dưa Hấu | Cổ Tích Việt Nam"),
        ("yt_s10", "Bạch Tuyết Và Bảy Chú Lùn | KONDOSAN"),
        ("yt_s11", "Cô Bé Lọ Lem | KONDOSAN"),
        ("yt_s12", "Ba Chú Heo Con | KONDOSAN"),
        ("yt_s13", "Rùa và Thỏ | KONDOSAN"),
        ("yt_s14", "Vịt con xấu xí | KONDOSAN"),
        ("yt_s15", "Nàng Tiên Cá | KONDOSAN"),
        ("yt_s16", "Peter Pan | KONDOSAN"),
    ]

    for sid, title in seed_specs:
        mp3 = audio_dir / f"{sid}.mp3"
        mp3.write_bytes(b"ID3" + b"\x00" * 256)
        storage.upsert_story(
            story_id=sid,
            youtube_id=sid,
            title=title,
            channel="KONDOSAN Vietnamese - Truyện cổ tích",
            duration_sec=500,
            query_hint=title,
            file_path=str(mp3),
            size_bytes=mp3.stat().st_size,
            mark_played=False,
        )

    seen_ids: list[str] = []
    seen_series: list[str] = []
    last_id = ""
    for _ in range(15):
        resp = client.post(
            "/api/story/next",
            json={"exclude_id": last_id} if last_id else {},
            headers={"X-Device-Token": "tok-seq"},
        )
        assert resp.status_code == 200
        data = resp.json()
        assert data["ok"] is True
        sid = data["story"]["id"]
        title = data["story"]["title"]
        assert sid not in seen_ids, f"Repeated story {sid} within 15 consecutive /api/story/next calls"
        seen_ids.append(sid)
        seen_series.append(extract_story_series_key(title))
        last_id = sid

        # Verify play_count and last_played_at are updated consistently
        row = storage.get_story(sid)
        assert row is not None
        assert row.play_count == 1
        assert row.last_played_at is not None

    # Verify history recorded all 15 next actions
    hist = storage.list_history(limit=20)
    assert len(hist) == 15
    assert [h.story_id for h in hist] == list(reversed(seen_ids))

    # Wolf series must never appear consecutively and at most 2 times in 15 plays (series cooldown=8)
    wolf_key = extract_story_series_key("Sói và bảy chú dê con")
    wolf_positions = [i for i, sk in enumerate(seen_series) if sk == wolf_key]
    assert len(wolf_positions) <= 2
    for a, b in zip(wolf_positions, wolf_positions[1:]):
        assert b - a >= 8

    # Also verify calling WITHOUT exclude_id still avoids recent history (no immediate repeat)
    resp_no_excl = client.post(
        "/api/story/next",
        json={},
        headers={"X-Device-Token": "tok-seq"},
    )
    assert resp_no_excl.status_code == 200
    assert resp_no_excl.json()["story"]["id"] not in seen_ids[-15:]

    storage.close()


def test_next_story_api_skips_exact_duplicate_titles(tmp_path: Path) -> None:
    cfg = AppConfig(device_token="tok-dup", data_dir=tmp_path / "data")
    cfg.ensure_directories()
    app = create_app(
        config=cfg,
        ai_client=StubAIClient('{"safe":true,"transcript":"","action":"next","reply_text":"OK"}'),  # type: ignore[arg-type]
        youtube_resolver=StubYouTube(cfg.audio_cache_dir),  # type: ignore[arg-type]
        tts_service=StubTTS(cfg.tts_cache_dir),  # type: ignore[arg-type]
    )
    client = TestClient(app)
    storage = app.state.storage
    audio_dir = cfg.audio_cache_dir

    stories = [
        ("yt_wolf_a", "Chó sói và bảy chú dê con | KONDOSAN Vietnamese"),
        ("yt_wolf_b", "Sói và bảy chú dê con (Wolf and Seven Little Goats) | KONDOSAN"),
        ("yt_wolf_c", "Sói và bảy chú dê con (Wolf and 7 Little Goats) | Hoạt hình"),
        ("yt_tamcam", "Tấm Cám | Kể Bé Nghe"),
        ("yt_ruatho", "Rùa và Thỏ | KONDOSAN"),
    ]
    for sid, title in stories:
        mp3 = audio_dir / f"{sid}.mp3"
        mp3.write_bytes(b"ID3" + b"\x00" * 256)
        storage.upsert_story(
            story_id=sid,
            youtube_id=sid,
            title=title,
            channel="KONDOSAN Vietnamese - Truyện cổ tích",
            duration_sec=500,
            query_hint=title,
            file_path=str(mp3),
            size_bytes=mp3.stat().st_size,
            mark_played=False,
        )

    # Excluding yt_wolf_a must NOT pick yt_wolf_b or yt_wolf_c since normalized title matches!
    r = client.post(
        "/api/story/next",
        json={"exclude_id": "yt_wolf_a"},
        headers={"X-Device-Token": "tok-dup"},
    )
    assert r.status_code == 200
    assert r.json()["story"]["id"] in {"yt_tamcam", "yt_ruatho"}
    storage.close()


def test_voice_turn_play_story_and_next_share_history_and_play_count(tmp_path: Path) -> None:
    """Story played via /api/voice/turn updates play_count + history and is excluded by /api/story/next."""
    from tests.test_api import _make_dummy_wav

    cfg = AppConfig(device_token="tok-mix", data_dir=tmp_path / "data")
    cfg.ensure_directories()
    ai_json = (
        '{"safe": true, "transcript": "Kể chuyện Tấm Cám", '
        '"action": "play_story", "story_query": "Tấm Cám", '
        '"sleep_minutes": null, "reply_text": "Thỏ mở Tấm Cám nhé!"}'
    )
    app = create_app(
        config=cfg,
        ai_client=StubAIClient(ai_json),  # type: ignore[arg-type]
        tts_service=StubTTS(cfg.tts_cache_dir),  # type: ignore[arg-type]
    )
    client = TestClient(app)
    storage = app.state.storage
    audio_dir = cfg.audio_cache_dir

    for sid, title in (
        ("yt_tamcam", "Tấm Cám | Kể Bé Nghe"),
        ("yt_thachsanh", "Thạch Sanh | Kể Chuyện Cổ Tích"),
        ("yt_ruatho", "Rùa và Thỏ | KONDOSAN"),
    ):
        mp3 = audio_dir / f"{sid}.mp3"
        mp3.write_bytes(b"ID3" + b"\x00" * 256)
        storage.upsert_story(
            story_id=sid,
            youtube_id=sid,
            title=title,
            channel="Kể Chuyện Cổ Tích",
            duration_sec=500,
            query_hint=title,
            file_path=str(mp3),
            size_bytes=mp3.stat().st_size,
            mark_played=False,
        )

    # Play Tấm Cám via voice turn (uses real YouTubeSafeResolver Tier-1 cache hit)
    rv = client.post(
        "/api/voice/turn",
        content=_make_dummy_wav(),
        headers={"Content-Type": "audio/wav", "X-Device-Token": "tok-mix"},
    )
    assert rv.status_code == 200
    assert rv.json()["story"]["id"] == "yt_tamcam"

    tc_row = storage.get_story("yt_tamcam")
    assert tc_row is not None
    assert tc_row.play_count == 1
    assert tc_row.last_played_at is not None

    # Next story WITHOUT passing exclude_id still avoids yt_tamcam via shared history!
    rn = client.post("/api/story/next", json={}, headers={"X-Device-Token": "tok-mix"})
    assert rn.status_code == 200
    next_id = rn.json()["story"]["id"]
    assert next_id != "yt_tamcam"
    next_row = storage.get_story(next_id)
    assert next_row is not None
    assert next_row.play_count == 1
    assert next_row.last_played_at is not None
    storage.close()
