"""Tests for YouTube safe filtering, allowlist priority, and Tier 1 cache matching."""

from __future__ import annotations

from pathlib import Path

from app.models import ParentSettings
from app.storage import Storage
from app.youtube import YouTubeSafeResolver, is_safe_candidate, score_candidate


def _base_entry(**overrides: object) -> dict[str, object]:
    entry: dict[str, object] = {
        "id": "abc123XYZ01",
        "title": "Kể chuyện cổ tích Tấm Cám cho bé ngủ ngon",
        "channel": "Kể Chuyện Cổ Tích",
        "uploader": "Kể Chuyện Cổ Tích",
        "duration": 540,
        "is_live": False,
        "live_status": "not_live",
        "age_limit": 0,
        "description": "Truyện cổ tích Việt Nam hay nhất dành cho thiếu nhi.",
    }
    entry.update(overrides)
    return entry


def test_duration_bounds_reject_shorts_and_compilations() -> None:
    settings = ParentSettings()

    ok_short, reason_short, _ = is_safe_candidate(
        _base_entry(duration=55),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_short is False
    assert reason_short.startswith("too_short")

    ok_long, reason_long, _ = is_safe_candidate(
        _base_entry(duration=3600),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_long is False
    assert reason_long.startswith("too_long")

    ok_good, reason_good, is_allowlisted = is_safe_candidate(
        _base_entry(duration=600),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_good is True
    assert reason_good == "ok"
    assert is_allowlisted is True


def test_rejects_live_and_age_restricted() -> None:
    settings = ParentSettings()

    ok_live, reason_live, _ = is_safe_candidate(
        _base_entry(is_live=True),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_live is False
    assert reason_live == "is_live"

    ok_age, reason_age, _ = is_safe_candidate(
        _base_entry(age_limit=18),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_age is False
    assert reason_age.startswith("age_limit")


def test_blocklist_blocks_horror_remix_without_false_positive_on_ma_luong() -> None:
    settings = ParentSettings()

    ok_horror, reason_horror, _ = is_safe_candidate(
        _base_entry(title="Truyện ma kinh dị lúc nửa đêm"),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_horror is False
    assert reason_horror.startswith("blocked_keyword")

    ok_remix, _, _ = is_safe_candidate(
        _base_entry(title="Tấm Cám Remix cực căng DJ Nonstop"),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_remix is False

    # Vietnamese fairy tale 'Cây Bút Thần Mã Lương' must NOT be falsely blocked by word 'ma'
    ok_ma_luong, reason_ml, _ = is_safe_candidate(
        _base_entry(title="Cổ tích Cây Bút Thần Mã Lương cho bé"),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_ma_luong is True, f"Unexpectedly rejected: {reason_ml}"

    # 'Truyện Cổ Tích Kinh Điển' must NOT be falsely blocked by folded 'kinh di'
    ok_classic, reason_classic, _ = is_safe_candidate(
        _base_entry(
            title="Chó sói và bảy chú dê con",
            description="Truyện Cổ Tích Kinh Điển Đẹp Nhất dành cho trẻ em.",
        ),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_classic is True, f"Unexpectedly rejected: {reason_classic}"

    # 'chú dê con - Máy bắn cỏ khô' must NOT be falsely blocked by folded 'con ma'
    ok_goat_machine, reason_gm, _ = is_safe_candidate(
        _base_entry(title="Sói và bảy chú dê con - Máy bắn cỏ khô của Dê thiên tài"),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_goat_machine is True, f"Unexpectedly rejected: {reason_gm}"

    # Unaccented 'truyen kinh di' MUST still be blocked
    ok_unaccented_horror, reason_uh, _ = is_safe_candidate(
        _base_entry(title="Ke truyen kinh di nua dem"),
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_unaccented_horror is False
    assert reason_uh.startswith("blocked_keyword")


def test_strict_allowlist_and_ranking() -> None:
    settings = ParentSettings()
    unlisted = _base_entry(channel="Random Uploader", uploader="Random Uploader")
    listed = _base_entry(channel="Quà Tặng Cuộc Sống", uploader="Quà Tặng Cuộc Sống")

    ok_strict, reason_strict, _ = is_safe_candidate(
        unlisted,
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=True,
    )
    assert ok_strict is False
    assert reason_strict == "not_in_allowlist"

    ok_open, _, allow_unlisted = is_safe_candidate(
        unlisted,
        blocked_keywords=settings.blocked_keywords,
        allowed_channels=settings.allowed_channels,
        strict_allowlist_only=False,
    )
    assert ok_open is True
    assert allow_unlisted is False

    assert score_candidate(listed, "Tấm Cám", True) > score_candidate(unlisted, "Tấm Cám", False)


def test_tier1_cache_fuzzy_match(tmp_path: Path) -> None:
    storage = Storage(tmp_path / "test.db")
    audio_dir = tmp_path / "audio"
    audio_dir.mkdir()
    mp3 = audio_dir / "yt_tamcam01.mp3"
    mp3.write_bytes(b"ID3" + b"\x00" * 1024)

    storage.upsert_story(
        story_id="yt_tamcam01",
        youtube_id="tamcam01",
        title="Truyện Cổ Tích Tấm Cám - Quà Tặng Cuộc Sống",
        channel="Quà Tặng Cuộc Sống",
        duration_sec=500,
        query_hint="Tấm Cám",
        file_path=str(mp3),
        size_bytes=mp3.stat().st_size,
    )

    resolver = YouTubeSafeResolver(
        storage=storage,
        audio_dir=audio_dir,
        stories_meta_dir=tmp_path / "stories",
        tmp_dir=tmp_path / "tmp",
    )
    hit = resolver.find_in_cache("tam cam", ParentSettings())
    assert hit is not None
    assert hit.id == "yt_tamcam01"

    miss = resolver.find_in_cache("Sơn Tinh Thủy Tinh", ParentSettings())
    assert miss is None
    storage.close()


def test_import_channel_helpers_and_precached_upsert(tmp_path: Path) -> None:
    from scripts.import_channel import (
        extract_channel_handle,
        extract_query_hint,
        merge_allowed_channels,
        normalize_channel_url,
    )

    assert normalize_channel_url("https://www.youtube.com/@kondosanvietnamese") == (
        "https://www.youtube.com/@kondosanvietnamese/videos"
    )
    assert normalize_channel_url("@kondosanvietnamese") == (
        "https://www.youtube.com/@kondosanvietnamese/videos"
    )
    assert extract_channel_handle(
        "https://www.youtube.com/@kondosanvietnamese/videos",
        {"uploader_id": "@kondosanvietnamese"},
    ) == "@kondosanvietnamese"
    assert extract_query_hint(
        "Cô bé Lọ Lem (MỚI) | KONDOSAN Vietnamese - Truyện cổ tích việt nam"
    ) == "Cô bé Lọ Lem"
    assert merge_allowed_channels(
        ["Quà Tặng Cuộc Sống"],
        ["@kondosanvietnamese", "KONDOSAN Vietnamese - Truyện cổ tích", "quà tặng cuộc sống"],
    ) == [
        "Quà Tặng Cuộc Sống",
        "@kondosanvietnamese",
        "KONDOSAN Vietnamese - Truyện cổ tích",
    ]

    storage = Storage(tmp_path / "precache.db")
    mp3 = tmp_path / "yt_abc12345.mp3"
    mp3.write_bytes(b"ID3" + b"\x00" * 128)
    saved = storage.upsert_story(
        story_id="yt_abc12345",
        youtube_id="abc12345",
        title="Cô bé Lọ Lem | KONDOSAN",
        channel="KONDOSAN Vietnamese - Truyện cổ tích",
        duration_sec=666,
        query_hint="Cô bé Lọ Lem",
        file_path=str(mp3),
        size_bytes=mp3.stat().st_size,
        mark_played=False,
    )
    assert saved.play_count == 0
    assert saved.last_played_at is None
    storage.close()


def test_resolve_story_enforces_series_cap_on_future_downloads(tmp_path: Path) -> None:
    import asyncio

    storage = Storage(tmp_path / "cap.db")
    audio_dir = tmp_path / "audio"
    audio_dir.mkdir()

    # Seed 3 cached episodes of Wolf & 7 Goats (at cap=3)
    for idx, (sid, title, plays) in enumerate(
        [
            ("yt_wolf01", "Sói và bảy chú dê con - Trang trại | KONDOSAN", 7),
            ("yt_wolf02", "Sói và bảy chú dê con - Ai Cập | KONDOSAN", 5),
            ("yt_wolf03", "Sói và bảy chú dê con - New York | KONDOSAN", 2),
        ]
    ):
        mp3 = audio_dir / f"{sid}.mp3"
        mp3.write_bytes(b"ID3" + b"\x00" * 512)
        storage.upsert_story(
            story_id=sid,
            youtube_id=sid[3:],
            title=title,
            channel="KONDOSAN Vietnamese - Truyện cổ tích",
            duration_sec=600,
            query_hint=title,
            file_path=str(mp3),
            size_bytes=mp3.stat().st_size,
            mark_played=False,
        )
        with storage._lock:
            storage._conn.execute("UPDATE stories SET play_count = ? WHERE id = ?", (plays, sid))
            storage._conn.commit()

    resolver = YouTubeSafeResolver(
        storage=storage,
        audio_dir=audio_dir,
        stories_meta_dir=tmp_path / "stories",
        tmp_dir=tmp_path / "tmp",
    )
    settings = ParentSettings(max_episodes_per_series=3)

    # Explicit request "kể chuyện Sói và dê" matches Tier-1 cache directly
    hit = resolver.find_in_cache("kể chuyện Sói và dê", settings)
    assert hit is not None
    assert hit.id in {"yt_wolf01", "yt_wolf02", "yt_wolf03"}

    # Request that misses Tier-1 cache and hits Tier-2 YouTube returning a 4th Wolf episode
    # must NOT trigger a new download when Wolf series is already at cap!
    search_called = False
    transcode_called = False

    async def fake_search(_query: str):
        nonlocal search_called
        search_called = True
        return [
            {
                "id": "wolf04XXXX",
                "title": "Sói và bảy chú dê con - Chuyến phiêu lưu Dubai | KONDOSAN",
                "channel": "KONDOSAN Vietnamese - Truyện cổ tích",
                "uploader": "KONDOSAN Vietnamese - Truyện cổ tích",
                "duration": 620,
                "is_live": False,
                "live_status": "not_live",
                "age_limit": 0,
            }
        ]

    async def fail_if_called(*_args, **_kwargs):
        nonlocal transcode_called
        transcode_called = True
        raise AssertionError("Should never download a 4th episode when series is at cap!")

    resolver._search_youtube = fake_search  # type: ignore[method-assign]
    resolver._fetch_video_info = fail_if_called  # type: ignore[method-assign]
    resolver._start_progressive_transcode = fail_if_called  # type: ignore[method-assign]

    # With allow_series_fallback=True, serves least-played cached episode without downloading
    res = asyncio.run(
        resolver.resolve_story(
            query="Chuyến phiêu lưu thành phố Dubai sa mạc",
            settings=settings,
            allow_series_fallback=True,
        )
    )
    assert search_called is True
    assert transcode_called is False
    assert res is not None
    assert res.cached is True
    assert res.id == "yt_wolf03"  # least played (plays=2)

    # With allow_series_fallback=False, returns None without downloading
    res_strict = asyncio.run(
        resolver.resolve_story(
            query="Chuyến phiêu lưu thành phố Dubai sa mạc",
            settings=settings,
            allow_series_fallback=False,
        )
    )
    assert transcode_called is False
    assert res_strict is None
    storage.close()


def test_import_channel_dry_run_and_seed_helpers(tmp_path: Path, monkeypatch) -> None:
    import asyncio
    from app.config import AppConfig
    from scripts import import_channel as ic
    from scripts import seed_stories as ss

    assert ss._is_compilation_title("Tuyển tập 10 truyện cổ tích hay nhất") is True
    assert ss._is_compilation_title("Cổ tích Sọ Dừa | Kể Bé Nghe") is False
    assert ss._title_matches_query("Truyện cổ tích Sơn Tinh Thủy Tinh cho bé", "Sơn Tinh Thủy Tinh") is True
    assert ss._title_matches_query("Truyện cổ tích Tấm Cám", "Sơn Tinh Thủy Tinh") is False

    fake_playlist = {
        "channel": "KONDOSAN Vietnamese - Truyện cổ tích",
        "uploader_id": "@kondosanvietnamese",
        "entries": [
            {
                "id": f"wolfVid{i:04d}",
                "title": f"Sói và bảy chú dê con - Tập {i} | KONDOSAN",
                "duration": 600,
                "view_count": 10000 - i,
            }
            for i in range(8)
        ]
        + [
            {"id": "soloVid0001", "title": "Rùa và Thỏ | KONDOSAN", "duration": 500, "view_count": 5000},
            {"id": "soloVid0002", "title": "Ba Chú Heo Con | KONDOSAN", "duration": 500, "view_count": 4000},
        ],
    }

    async def fake_fetch(_url: str, timeout_sec: float = 120.0):
        return fake_playlist

    monkeypatch.setattr(ic, "fetch_channel_playlist", fake_fetch)

    cfg = AppConfig(data_dir=tmp_path / "data")
    summary = asyncio.run(
        ic.import_channel(
            channel_url="https://www.youtube.com/@kondosanvietnamese",
            config=cfg,
            limit=20,
            max_per_series=3,
            dry_run=True,
        )
    )
    assert len(summary.sample_titles) == 5  # 3 wolf + 2 solo
    assert summary.skipped_series_cap == 5
