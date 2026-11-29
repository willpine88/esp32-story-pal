"""Unit tests for smart non-repeating story selection and title/series normalization."""

from __future__ import annotations

import random
from pathlib import Path

from fastapi.testclient import TestClient

from app.config import AppConfig
from app.main import create_app
from app.models import CachedStoryItem
from app.story_selector import (
    count_series_episodes,
    extract_story_series_key,
    format_announcement_title,
    normalize_story_title,
    plan_series_cap_pruning,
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


def test_series_key_handles_moi_two_stories_pipes_channel_prefix_and_colons() -> None:
    # (MỚI) and "2 Câu Chuyện" variants collapse into the same series key
    assert extract_story_series_key("Cô bé Lọ Lem | KONDOSAN") == "lo lem"
    assert extract_story_series_key("Lọ Lem - 2 Câu Chuyện (Cinderella) | KONDOSAN") == "lo lem"
    assert extract_story_series_key("2 Câu Chuyện - Cô bé Lọ Lem | KONDOSAN") == "lo lem"
    assert extract_story_series_key("Cô bé Lọ Lem 2 Câu Chuyện | KONDOSAN") == "lo lem"

    # Snow White variants share one canonical series key
    assert (
        extract_story_series_key("Bạch Tuyết và Bảy Chú Lùn (MỚI) (Snow White) | KONDOSAN")
        == extract_story_series_key("Bạch Tuyết - 2 Câu Chuyện (Snow White) | KONDOSAN")
        == extract_story_series_key("Bạch Tuyết - Kế Hoạch Của Phù Thủy | KONDOSAN")
        == "bach tuyet"
    )

    # Unicode pipe ┃ and Cây Khế / Ăn Khế Trả Vàng alias
    assert (
        extract_story_series_key("Truyện Ăn Khế trả Vàng┃Truyện Cổ Tích Cây Khế┃Truyện Dân Gian")
        == extract_story_series_key("Cây Khế")
        == "an khe tra vang"
    )

    # Leading channel name segment is stripped when channel matches
    assert (
        extract_story_series_key("Miền Cổ Tích - Cây tre trăm đốt", channel="Miền Cổ Tích")
        == "cay tre tram dot"
    )

    # Colon subtitle separator and leading "Kể chuyện cổ tích" prefix
    assert (
        extract_story_series_key("Thạch Sanh: Cây Đàn Thần Và Niêu Cơm Kỳ Diệu")
        == extract_story_series_key("Kể chuyện cổ tích Thạch Sanh -Truyện kể hay nhất cho bé")
        == "thach sanh"
    )


def test_series_weighted_equally_with_standalone_and_picks_least_played_inside_series() -> None:
    # 19 unplayed wolf episodes + 9 already-played standalone stories -> 10 distinct series.
    # Unplayed wolf episodes must NOT starve standalone stories with play_count >= 1!
    wolf_eps = [
        _make_item(
            f"yt_wolf_{i:02d}",
            f"Sói và bảy chú dê con - Tập {i} | KONDOSAN",
            play_count=0,
        )
        for i in range(19)
    ]
    standalones = [
        _make_item(
            f"yt_solo_{i:02d}",
            f"{title} | Cổ Tích",
            play_count=i + 1,
            last_played_at="2026-11-28T12:00:00+00:00",
        )
        for i, title in enumerate(
            [
                "Tấm Cám",
                "Thạch Sanh",
                "Sơn Tinh Thủy Tinh",
                "Sọ Dừa",
                "Cây Tre Trăm Đốt",
                "Rùa và Thỏ",
                "Ba Chú Heo Con",
                "Nàng Tiên Cá",
                "Cô Bé Quàng Khăn Đỏ",
            ]
        )
    ]
    catalog = wolf_eps + standalones
    rng = random.Random(12345)
    wolf_key = extract_story_series_key(wolf_eps[0].title)
    wolf_picks = 0
    for _ in range(500):
        chosen = select_next_story(catalog, rng=rng)
        assert chosen is not None
        if extract_story_series_key(chosen.title) == wolf_key:
            wolf_picks += 1

    # Expected ~50/500 (10%); definitely not ~100% (old bug) or ~68% (unweighted episode ratio)
    assert 20 <= wolf_picks <= 90, f"Unexpected wolf selection frequency: {wolf_picks}/500"

    # Inside a single series, least-played episode is always picked first
    wolf_ranked = [
        _make_item("yt_w_high", "Sói và bảy chú dê con - Tập A", play_count=7, last_played_at="2026-11-28T12:05:00+00:00"),
        _make_item("yt_w_mid", "Sói và bảy chú dê con - Tập B", play_count=5, last_played_at="2026-11-28T12:06:00+00:00"),
        _make_item("yt_w_low", "Sói và bảy chú dê con - Tập C", play_count=2, last_played_at="2026-11-28T12:07:00+00:00"),
    ]
    picked = select_next_story(wolf_ranked, rng=random.Random(1))
    assert picked is not None
    assert picked.id == "yt_w_low"


def test_plan_series_cap_pruning_keeps_most_played_tie_newest() -> None:
    def _ep(sid: str, title: str, plays: int, created_at: str) -> CachedStoryItem:
        item = _make_item(sid, title, play_count=plays)
        item.created_at = created_at
        return item

    items = [
        _ep("yt_w1", "Sói và bảy chú dê con - Tập 1", 7, "2026-11-28T12:01:00+00:00"),
        _ep("yt_w2", "Sói và bảy chú dê con - Tập 2", 5, "2026-11-28T12:02:00+00:00"),
        _ep("yt_w3", "Sói và bảy chú dê con - Tập 3", 2, "2026-11-28T12:03:00+00:00"),
        _ep("yt_w4", "Sói và bảy chú dê con - Tập 4", 2, "2026-11-28T12:09:00+00:00"),  # tie plays=2, NEWER
        _ep("yt_w5", "Sói và bảy chú dê con - Tập 5", 1, "2026-11-28T12:10:00+00:00"),
        _ep("yt_solo", "Tấm Cám | Kể Bé Nghe", 0, "2026-11-28T10:00:00+00:00"),
    ]

    kept, removed = plan_series_cap_pruning(items, 3)
    kept_ids = {s.id for s in kept}
    removed_ids = {s.id for s in removed}
    assert kept_ids == {"yt_w1", "yt_w2", "yt_w4", "yt_solo"}
    assert removed_ids == {"yt_w3", "yt_w5"}
    assert count_series_episodes(kept) == {"soi va bay chu de con": 3, "tam cam": 1}

    # Cap 0 = unlimited
    kept_unlim, removed_unlim = plan_series_cap_pruning(items, 0)
    assert len(kept_unlim) == len(items)
    assert removed_unlim == []


def test_enforce_series_cap_api_and_settings_update_deletes_files_and_db_rows(tmp_path: Path) -> None:
    from tests.test_api import _make_dummy_wav

    cfg = AppConfig(device_token="tok-cap", data_dir=tmp_path / "data")
    cfg.ensure_directories()
    ai_json = (
        '{"safe": true, "transcript": "kể chuyện Sói và dê", '
        '"action": "play_story", "story_query": "Sói và dê", '
        '"sleep_minutes": null, "reply_text": "Thỏ mở chuyện Sói và dê nha!"}'
    )
    app = create_app(
        config=cfg,
        ai_client=StubAIClient(ai_json),  # type: ignore[arg-type]
        tts_service=StubTTS(cfg.tts_cache_dir),  # type: ignore[arg-type]
    )
    client = TestClient(app)
    storage = app.state.storage
    audio_dir = cfg.audio_cache_dir
    meta_dir = cfg.stories_meta_dir

    # Seed 5 wolf episodes + 1 standalone story after startup
    specs = [
        ("yt_w1", "Sói và bảy chú dê con - Trang trại | KONDOSAN", 5, "2026-11-28T12:01:00+00:00"),
        ("yt_w2", "Sói và bảy chú dê con - Ai Cập | KONDOSAN", 3, "2026-11-28T12:02:00+00:00"),
        ("yt_w3", "Sói và bảy chú dê con - New York | KONDOSAN", 1, "2026-11-28T12:03:00+00:00"),
        ("yt_w4", "Sói và bảy chú dê con - Tokyo | KONDOSAN", 1, "2026-11-28T12:09:00+00:00"),
        ("yt_w5", "Chó sói và bảy chú dê con - Dubai | KONDOSAN", 0, "2026-11-28T12:10:00+00:00"),
        ("yt_tc", "Tấm Cám | Kể Bé Nghe", 2, "2026-11-28T10:00:00+00:00"),
    ]
    for sid, title, plays, created_at in specs:
        mp3 = audio_dir / f"{sid}.mp3"
        mp3.write_bytes(b"ID3" + b"\x00" * 1021)
        meta = meta_dir / f"{sid}.json"
        meta.write_text("{}", encoding="utf-8")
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
        # Set exact play_count and created_at for deterministic tie-break testing
        with storage._lock:
            storage._conn.execute(
                "UPDATE stories SET play_count = ?, created_at = ? WHERE id = ?",
                (plays, created_at, sid),
            )
            storage._conn.commit()

    # Enforce default cap=3 via API
    resp = client.post("/api/parent/stories/enforce-series-cap")
    assert resp.status_code == 200
    body = resp.json()
    assert body["max_episodes_per_series"] == 3
    assert body["removed_count"] == 2
    assert body["bytes_freed"] == 2048
    assert body["total_cached_before"] == 6
    assert body["total_cached_after"] == 4
    assert body["series_before"]["soi va bay chu de con"] == 5
    assert body["series_after"]["soi va bay chu de con"] == 3
    removed_ids = {r["id"] for r in body["removed"]}
    assert removed_ids == {"yt_w3", "yt_w5"}
    for rid in removed_ids:
        assert not (audio_dir / f"{rid}.mp3").exists()
        assert not (meta_dir / f"{rid}.json").exists()
        assert storage.get_story(rid) is None

    # Explicit voice request "kể chuyện Sói và dê" still works and picks one of the kept wolf episodes
    rv = client.post(
        "/api/voice/turn",
        content=_make_dummy_wav(),
        headers={"Content-Type": "audio/wav", "X-Device-Token": "tok-cap"},
    )
    assert rv.status_code == 200
    vbody = rv.json()
    assert vbody["story"] is not None
    assert vbody["story"]["id"] in {"yt_w1", "yt_w2", "yt_w4"}

    # Lowering max_episodes_per_series in Parent Settings triggers immediate pruning
    r_set = client.post("/api/parent/settings", json={"max_episodes_per_series": 2})
    assert r_set.status_code == 200
    assert r_set.json()["max_episodes_per_series"] == 2
    remaining_ids = {s.id for s in storage.list_stories()}
    assert len(remaining_ids) == 3  # 2 wolf + 1 Tấm Cám
    assert "yt_tc" in remaining_ids
    storage.close()
