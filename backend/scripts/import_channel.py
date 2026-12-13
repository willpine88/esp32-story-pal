#!/usr/bin/env python3
"""Pre-cache safe fairy-tale stories from a YouTube channel into Story Backend.

Usage inside container:
    docker exec esp32-story-pal-backend python scripts/import_channel.py \\
        https://www.youtube.com/@kondosanvietnamese [--limit 60]
"""

from __future__ import annotations

import argparse
import asyncio
import json
import logging
import re
import sys
import unicodedata
from collections import Counter
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Optional
from urllib.parse import urlparse

# Ensure backend root (/srv/story-backend or local backend/) is importable when invoked directly.
BACKEND_ROOT = Path(__file__).resolve().parent.parent
if str(BACKEND_ROOT) not in sys.path:
    sys.path.insert(0, str(BACKEND_ROOT))

from app.config import AppConfig
from app.models import ParentSettingsUpdate
from app.storage import Storage
from app.story_selector import count_series_episodes, extract_story_series_key
from app.youtube import (
    MAX_DURATION_SEC,
    MIN_DURATION_SEC,
    YouTubeSafeResolver,
    is_safe_candidate,
)

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s %(levelname)s [import_channel] %(message)s",
)
logger = logging.getLogger("import_channel")

ALLOWED_YOUTUBE_HOSTS = {
    "youtube.com",
    "www.youtube.com",
    "m.youtube.com",
}
HANDLE_RE = re.compile(r"/@([A-Za-z0-9._-]+)")
PAREN_TAG_RE = re.compile(r"\((?:MỚI|NEW|4K|HD|FULL|[^)]{1,40})\)", flags=re.IGNORECASE)


def normalize_channel_url(raw_url: str) -> str:
    """Validate and normalize a YouTube channel URL to its /videos tab."""
    url = raw_url.strip()
    if url.startswith("@"):
        url = f"https://www.youtube.com/{url}"
    parsed = urlparse(url)
    if parsed.scheme not in ("http", "https"):
        raise ValueError(f"Unsupported URL scheme: {parsed.scheme!r}")
    host = (parsed.hostname or "").lower()
    if host not in ALLOWED_YOUTUBE_HOSTS:
        raise ValueError(f"Only youtube.com channel URLs are supported, got {host!r}")

    path = parsed.path.rstrip("/")
    if not path:
        raise ValueError("Channel URL is missing a channel path")
    if not path.endswith(("/videos", "/playlists", "/streams")):
        path = f"{path}/videos"
    return f"https://www.youtube.com{path}"


def extract_channel_handle(url: str, playlist_meta: dict[str, Any]) -> str:
    """Extract @handle from playlist metadata or URL."""
    for key in ("uploader_id", "channel_handle"):
        val = str(playlist_meta.get(key) or "").strip()
        if val.startswith("@"):
            return val
    match = HANDLE_RE.search(url)
    if match:
        return f"@{match.group(1)}"
    return ""


def extract_query_hint(title: str) -> str:
    """Build a concise Vietnamese query hint from a YouTube video title."""
    nfc = unicodedata.normalize("NFC", title or "").strip()
    primary = nfc.split("|")[0].strip()
    primary = PAREN_TAG_RE.sub("", primary)
    # Keep letters, digits, combining marks, spaces, and basic punctuation
    cleaned_chars: list[str] = []
    for ch in primary:
        cat = unicodedata.category(ch)
        if cat[0] in ("L", "N", "M", "Z") or ch in "-,'":
            cleaned_chars.append(ch)
        else:
            cleaned_chars.append(" ")
    hint = " ".join("".join(cleaned_chars).split()).strip(" -,")
    return hint[:120] or nfc[:120]


def merge_allowed_channels(existing: list[str], additions: list[str]) -> list[str]:
    """Append new channel names/handles while preserving existing entries and order."""
    merged: list[str] = []
    seen: set[str] = set()
    for raw in list(existing) + list(additions):
        text = str(raw or "").strip()
        if text and text.lower() not in seen:
            merged.append(text)
            seen.add(text.lower())
    return merged


@dataclass
class ImportSummary:
    channel_url: str
    channel_name: str = ""
    channel_handle: str = ""
    total_videos: int = 0
    valid_duration_videos: int = 0
    safe_candidates: int = 0
    target_limit: int = 0
    remaining_candidates: int = 0
    downloaded: int = 0
    skipped_existing: int = 0
    skipped_series_cap: int = 0
    rejected_deep: int = 0
    failed: int = 0
    flat_rejected_reasons: dict[str, int] = field(default_factory=dict)
    deep_rejected_reasons: dict[str, int] = field(default_factory=dict)
    added_to_allowlist: list[str] = field(default_factory=list)
    sample_titles: list[str] = field(default_factory=list)
    failed_ids: list[str] = field(default_factory=list)


async def fetch_channel_playlist(channel_url: str, timeout_sec: float = 120.0) -> dict[str, Any]:
    """Fetch channel flat playlist metadata using yt-dlp."""
    proc = await asyncio.create_subprocess_exec(
        "yt-dlp",
        "--flat-playlist",
        "--dump-single-json",
        "--no-warnings",
        "--skip-download",
        "--",
        channel_url,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.PIPE,
    )
    stdout, stderr = await asyncio.wait_for(proc.communicate(), timeout=timeout_sec)
    if proc.returncode != 0:
        err = stderr.decode("utf-8", errors="replace").strip()
        raise RuntimeError(f"yt-dlp channel listing failed: {err[:400]}")
    return json.loads(stdout.decode("utf-8", errors="replace"))


async def import_channel(
    *,
    channel_url: str,
    config: AppConfig,
    limit: Optional[int] = None,
    max_per_series: Optional[int] = None,
    sort_mode: str = "popular",
    concurrency: int = 2,
    delay_sec: float = 1.5,
    add_allowlist: bool = True,
    deep_check: bool = True,
    dry_run: bool = False,
) -> ImportSummary:
    """Import safe stories from a YouTube channel into Story Backend cache and SQLite DB."""
    normalized_url = normalize_channel_url(channel_url)
    summary = ImportSummary(channel_url=normalized_url)

    config.ensure_directories()
    storage = Storage(config.db_path)
    resolver = YouTubeSafeResolver(
        storage=storage,
        audio_dir=config.audio_cache_dir,
        stories_meta_dir=config.stories_meta_dir,
        tmp_dir=config.tmp_dir,
    )

    try:
        logger.info("Fetching channel playlist: %s", normalized_url)
        playlist = await fetch_channel_playlist(normalized_url)
        entries = [e for e in (playlist.get("entries") or []) if isinstance(e, dict)]

        channel_name = unicodedata.normalize(
            "NFC",
            str(playlist.get("channel") or playlist.get("uploader") or "").strip(),
        )
        channel_handle = extract_channel_handle(normalized_url, playlist)
        summary.channel_name = channel_name
        summary.channel_handle = channel_handle
        summary.total_videos = len(entries)

        settings = storage.get_settings()

        if add_allowlist and not dry_run:
            additions = [c for c in (channel_handle, channel_name) if c]
            if additions:
                merged = merge_allowed_channels(settings.allowed_channels, additions)
                if merged != settings.allowed_channels:
                    settings = storage.update_settings(
                        ParentSettingsUpdate(allowed_channels=merged)
                    )
                summary.added_to_allowlist = additions
                logger.info("Allowed channels updated with: %s", additions)

        flat_reasons: Counter[str] = Counter()
        safe_entries: list[tuple[int, dict[str, Any]]] = []
        valid_duration_count = 0

        for idx, raw_entry in enumerate(entries):
            entry = dict(raw_entry)
            if channel_name:
                entry.setdefault("channel", channel_name)
                entry.setdefault("uploader", channel_name)

            dur = entry.get("duration")
            is_live = entry.get("is_live") is True or str(
                entry.get("live_status") or ""
            ).lower() in {"is_live", "is_upcoming", "post_live"}
            if not is_live and isinstance(dur, (int, float)) and MIN_DURATION_SEC <= dur <= MAX_DURATION_SEC:
                valid_duration_count += 1

            ok, reason, _ = is_safe_candidate(
                entry,
                blocked_keywords=settings.blocked_keywords,
                allowed_channels=settings.allowed_channels,
                strict_allowlist_only=False,
            )
            if ok:
                safe_entries.append((idx, entry))
            else:
                flat_reasons[reason.split(":")[0]] += 1

        summary.valid_duration_videos = valid_duration_count
        summary.safe_candidates = len(safe_entries)
        summary.flat_rejected_reasons = dict(flat_reasons)

        if sort_mode == "popular":
            safe_entries.sort(
                key=lambda pair: (int(pair[1].get("view_count") or 0), -pair[0]),
                reverse=True,
            )
        # else "newest": keep original playlist order (newest first)

        ordered_entries = [entry for _, entry in safe_entries]

        if limit is None:
            target_limit = len(ordered_entries) if len(ordered_entries) <= 100 else 60
        elif limit <= 0:
            target_limit = len(ordered_entries)
        else:
            target_limit = min(limit, len(ordered_entries))

        summary.target_limit = target_limit
        logger.info(
            "Channel '%s' (%s): total=%d, valid_duration=%d, safe=%d, target_limit=%d, sort=%s",
            channel_name,
            channel_handle,
            summary.total_videos,
            summary.valid_duration_videos,
            summary.safe_candidates,
            target_limit,
            sort_mode,
        )

        effective_cap = (
            max(0, int(max_per_series))
            if max_per_series is not None
            else max(0, int(settings.max_episodes_per_series))
        )
        series_counts: Counter[str] = Counter(count_series_episodes(storage.list_stories()))

        if dry_run:
            dry_counts = Counter(series_counts)
            for entry in ordered_entries:
                if len(summary.sample_titles) >= target_limit:
                    break
                title = unicodedata.normalize("NFC", str(entry.get("title") or ""))
                ch = str(entry.get("channel") or entry.get("uploader") or channel_name or "")
                skey = extract_story_series_key(title, channel=ch) or str(entry.get("id") or "")
                if effective_cap > 0 and dry_counts[skey] >= effective_cap:
                    summary.skipped_series_cap += 1
                    continue
                dry_counts[skey] += 1
                summary.sample_titles.append(title)
            summary.remaining_candidates = max(
                0, summary.safe_candidates - len(summary.sample_titles) - summary.skipped_series_cap
            )
            return summary

        # Phase 1: Walk ordered candidates and separate already-cached vs to-download
        # Enforce per-series episode cap while queuing so one series cannot flood the cache.
        queue: list[tuple[dict[str, Any], str]] = []
        cursor = 0
        while cursor < len(ordered_entries) and (summary.skipped_existing + len(queue)) < target_limit:
            candidate = ordered_entries[cursor]
            cursor += 1
            video_id = str(candidate["id"]).strip()
            story_id = f"yt_{video_id}"
            existing = storage.get_story(story_id)
            existing_mp3 = config.audio_cache_dir / f"{story_id}.mp3"
            if existing and existing_mp3.is_file() and existing_mp3.stat().st_size > 0:
                summary.skipped_existing += 1
                if len(summary.sample_titles) < 12:
                    summary.sample_titles.append(existing.title)
                continue
            cand_title = unicodedata.normalize("NFC", str(candidate.get("title") or video_id))
            cand_ch = str(candidate.get("channel") or candidate.get("uploader") or channel_name or "")
            skey = extract_story_series_key(cand_title, channel=cand_ch) or story_id
            if effective_cap > 0 and series_counts[skey] >= effective_cap:
                summary.skipped_series_cap += 1
                continue
            series_counts[skey] += 1
            queue.append((candidate, skey))

        # Keep overflow entries handy in case deep check rejects any queued item
        overflow = ordered_entries[cursor:]
        overflow_lock = asyncio.Lock()
        stats_lock = asyncio.Lock()
        sem = asyncio.Semaphore(max(1, concurrency))
        deep_reasons: Counter[str] = Counter()

        async def pop_overflow() -> Optional[tuple[dict[str, Any], str]]:
            async with overflow_lock:
                while overflow:
                    cand = overflow.pop(0)
                    vid = str(cand["id"]).strip()
                    sid = f"yt_{vid}"
                    existing = storage.get_story(sid)
                    existing_mp3 = config.audio_cache_dir / f"{sid}.mp3"
                    if existing and existing_mp3.is_file() and existing_mp3.stat().st_size > 0:
                        async with stats_lock:
                            summary.skipped_existing += 1
                        continue
                    ctitle = unicodedata.normalize("NFC", str(cand.get("title") or vid))
                    cch = str(cand.get("channel") or cand.get("uploader") or channel_name or "")
                    cskey = extract_story_series_key(ctitle, channel=cch) or sid
                    if effective_cap > 0 and series_counts[cskey] >= effective_cap:
                        async with stats_lock:
                            summary.skipped_series_cap += 1
                        continue
                    series_counts[cskey] += 1
                    return cand, cskey
                return None

        async def release_series_slot(skey: str) -> None:
            async with overflow_lock:
                if series_counts[skey] > 0:
                    series_counts[skey] -= 1

        async def process_slot(initial_pair: tuple[dict[str, Any], str], slot_num: int) -> None:
            current: Optional[tuple[dict[str, Any], str]] = initial_pair
            while current is not None:
                candidate, reserved_skey = current
                video_id = str(candidate["id"]).strip()
                story_id = f"yt_{video_id}"

                async with sem:
                    meta_to_use = candidate
                    if deep_check:
                        full_info = await resolver._fetch_video_info(video_id)
                        if full_info:
                            meta_to_use = full_info
                            ok, reason, _ = is_safe_candidate(
                                full_info,
                                blocked_keywords=settings.blocked_keywords,
                                allowed_channels=settings.allowed_channels,
                                strict_allowlist_only=False,
                            )
                            if not ok:
                                logger.info(
                                    "[%d/%d] Deep-rejected %s (%s): %s",
                                    slot_num,
                                    len(queue),
                                    video_id,
                                    reason,
                                    candidate.get("title"),
                                )
                                await release_series_slot(reserved_skey)
                                async with stats_lock:
                                    summary.rejected_deep += 1
                                    deep_reasons[reason.split(":")[0]] += 1
                                if delay_sec > 0:
                                    await asyncio.sleep(min(delay_sec, 1.0))
                                current = await pop_overflow()
                                continue

                            full_title = unicodedata.normalize(
                                "NFC", str(full_info.get("title") or candidate.get("title") or video_id)
                            )
                            full_ch = str(
                                full_info.get("channel")
                                or full_info.get("uploader")
                                or channel_name
                                or ""
                            )
                            full_skey = extract_story_series_key(full_title, channel=full_ch) or story_id
                            if full_skey != reserved_skey and effective_cap > 0:
                                async with overflow_lock:
                                    if series_counts[reserved_skey] > 0:
                                        series_counts[reserved_skey] -= 1
                                    if series_counts[full_skey] >= effective_cap:
                                        capped_after_deep = True
                                    else:
                                        series_counts[full_skey] += 1
                                        reserved_skey = full_skey
                                        capped_after_deep = False
                                if capped_after_deep:
                                    async with stats_lock:
                                        summary.skipped_series_cap += 1
                                    current = await pop_overflow()
                                    continue

                    last_err: Optional[Exception] = None
                    mp3_path: Optional[Path] = None
                    for attempt in range(1, 3):
                        try:
                            mp3_path = await resolver._download_and_transcode(
                                video_id=video_id,
                                story_id=story_id,
                            )
                            break
                        except Exception as exc:
                            last_err = exc
                            logger.warning(
                                "[%d/%d] Attempt %d failed for %s: %s",
                                slot_num,
                                len(queue),
                                attempt,
                                video_id,
                                exc,
                            )
                            if attempt < 2:
                                await asyncio.sleep(max(2.0, delay_sec * 2))

                    if mp3_path is None:
                        await release_series_slot(reserved_skey)
                        async with stats_lock:
                            summary.failed += 1
                            summary.failed_ids.append(video_id)
                        logger.error(
                            "[%d/%d] Failed %s (%s): %s",
                            slot_num,
                            len(queue),
                            video_id,
                            candidate.get("title"),
                            last_err,
                        )
                        if delay_sec > 0:
                            await asyncio.sleep(delay_sec)
                        return

                    title = unicodedata.normalize(
                        "NFC",
                        str(meta_to_use.get("title") or candidate.get("title") or video_id).strip(),
                    )
                    channel = unicodedata.normalize(
                        "NFC",
                        str(
                            meta_to_use.get("channel")
                            or meta_to_use.get("uploader")
                            or channel_name
                            or ""
                        ).strip(),
                    )
                    duration_sec = int(meta_to_use.get("duration") or candidate.get("duration") or 0)
                    size_bytes = mp3_path.stat().st_size
                    query_hint = extract_query_hint(title)

                    story_meta_file = config.stories_meta_dir / f"{story_id}.json"
                    story_meta_file.write_text(
                        json.dumps(
                            {
                                "id": story_id,
                                "youtube_id": video_id,
                                "title": title,
                                "channel": channel,
                                "duration_sec": duration_sec,
                                "query_hint": query_hint,
                                "size_bytes": size_bytes,
                            },
                            ensure_ascii=False,
                            indent=2,
                        ),
                        encoding="utf-8",
                    )

                    storage.upsert_story(
                        story_id=story_id,
                        youtube_id=video_id,
                        title=title,
                        channel=channel,
                        duration_sec=duration_sec,
                        query_hint=query_hint,
                        file_path=str(mp3_path),
                        size_bytes=size_bytes,
                        mark_played=False,
                    )

                    async with stats_lock:
                        summary.downloaded += 1
                        if len(summary.sample_titles) < 12:
                            summary.sample_titles.append(title)
                        done_so_far = summary.downloaded

                    logger.info(
                        "[%d/%d] Cached %s (%.2f MB, %ds): %s",
                        done_so_far,
                        len(queue),
                        story_id,
                        size_bytes / (1024 * 1024),
                        duration_sec,
                        title[:80],
                    )

                    if delay_sec > 0:
                        await asyncio.sleep(delay_sec)
                    return

        tasks = [
            asyncio.create_task(process_slot(pair, i + 1))
            for i, pair in enumerate(queue)
        ]
        if tasks:
            await asyncio.gather(*tasks)

        summary.deep_rejected_reasons = dict(deep_reasons)
        summary.remaining_candidates = max(
            0,
            summary.safe_candidates
            - summary.downloaded
            - summary.skipped_existing
            - summary.skipped_series_cap
            - summary.rejected_deep
            - summary.failed,
        )
        return summary
    finally:
        storage.close()


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Import and pre-cache safe fairy-tale stories from a YouTube channel.",
    )
    parser.add_argument(
        "channel_url",
        help="YouTube channel URL or @handle (e.g. https://www.youtube.com/@kondosanvietnamese)",
    )
    parser.add_argument(
        "--limit",
        type=int,
        default=None,
        help="Max stories to cache (default: all if <=100 safe videos, else 60; 0 = unlimited)",
    )
    parser.add_argument(
        "--max-per-series",
        type=int,
        default=None,
        help="Max cached episodes per series (default: ParentSettings.max_episodes_per_series; 0 = unlimited)",
    )
    parser.add_argument(
        "--sort",
        choices=("popular", "newest"),
        default="popular",
        help="Selection order when limiting (default: popular by view_count)",
    )
    parser.add_argument(
        "--concurrency",
        type=int,
        default=2,
        help="Concurrent download/transcode workers (default: 2)",
    )
    parser.add_argument(
        "--delay",
        type=float,
        default=1.5,
        help="Polite sleep seconds between downloads per worker (default: 1.5)",
    )
    parser.add_argument(
        "--no-allowlist",
        action="store_true",
        help="Do not add the channel to ParentSettings.allowed_channels",
    )
    parser.add_argument(
        "--skip-deep-check",
        action="store_true",
        help="Skip per-video yt-dlp deep metadata inspection (faster, uses flat-playlist check only)",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="List and filter channel videos without downloading or modifying DB",
    )
    parser.add_argument(
        "--json-summary",
        action="store_true",
        help="Print final summary as JSON",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    args = build_parser().parse_args(argv)
    config = AppConfig.from_env()
    summary = asyncio.run(
        import_channel(
            channel_url=args.channel_url,
            config=config,
            limit=args.limit,
            max_per_series=args.max_per_series,
            sort_mode=args.sort,
            concurrency=max(1, min(args.concurrency, 4)),
            delay_sec=max(0.0, args.delay),
            add_allowlist=not args.no_allowlist,
            deep_check=not args.skip_deep_check,
            dry_run=args.dry_run,
        )
    )

    if args.json_summary:
        print(json.dumps(summary.__dict__, ensure_ascii=False, indent=2))
    else:
        print("\n=== Import Channel Summary ===")
        print(f"Channel:          {summary.channel_name} ({summary.channel_handle})")
        print(f"URL:              {summary.channel_url}")
        print(f"Total videos:     {summary.total_videos}")
        print(f"Valid (3-25m):    {summary.valid_duration_videos}")
        print(f"Safe candidates:  {summary.safe_candidates} (flat rejected: {summary.flat_rejected_reasons})")
        print(f"Target limit:     {summary.target_limit}")
        print(
            f"Results:          downloaded={summary.downloaded}, "
            f"skipped_existing={summary.skipped_existing}, "
            f"skipped_series_cap={summary.skipped_series_cap}, "
            f"rejected_deep={summary.rejected_deep}, "
            f"failed={summary.failed}"
        )
        print(f"Remaining safe:   {summary.remaining_candidates}")
        if summary.added_to_allowlist:
            print(f"Allowlist added:  {summary.added_to_allowlist}")
        if summary.sample_titles:
            print("Sample titles:")
            for title in summary.sample_titles[:10]:
                print(f"  - {title}")
        if summary.failed_ids:
            print(f"Failed video IDs: {', '.join(summary.failed_ids)}")

    return 0 if (summary.downloaded > 0 or summary.skipped_existing > 0 or args.dry_run) else 1


if __name__ == "__main__":
    raise SystemExit(main())
