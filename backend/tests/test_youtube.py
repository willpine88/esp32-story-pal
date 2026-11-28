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
