#!/usr/bin/env python3
"""Seed classic Vietnamese and world fairy tales into Story Backend safely.

Respects ParentSettings (allowed_channels priority, strict_allowlist_only,
blocked_keywords, max_episodes_per_series) and duration bounds (3-25 minutes).

Usage inside container:
    docker exec esp32-story-pal-backend python scripts/seed_stories.py --target 18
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

BACKEND_ROOT = Path(__file__).resolve().parent.parent
if str(BACKEND_ROOT) not in sys.path:
    sys.path.insert(0, str(BACKEND_ROOT))

from app.config import AppConfig
from app.models import ParentSettings
from app.storage import Storage
from app.story_selector import count_series_episodes, extract_story_series_key
from app.youtube import (
    YouTubeSafeResolver,
    fold_vietnamese,
    is_safe_candidate,
    meaningful_tokens,
    score_candidate,
)

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s %(levelname)s [seed_stories] %(message)s",
)
logger = logging.getLogger("seed_stories")

# Wholesome, age 5+ classic Vietnamese folk tales, Aesop fables & world fairy tales
# (excludes dark/scary tales).
CLASSIC_STORIES: tuple[str, ...] = (
    "Sơn Tinh Thủy Tinh",
    "Sọ Dừa",
    "Sự tích Trầu Cau",
    "Sự tích Bánh Chưng Bánh Giầy",
    "Sự tích Chú Cuội cung trăng",
    "Sự tích hoa cúc trắng",
    "Sự tích Hồ Gươm",
    "Ba lưỡi rìu",
    "Trí khôn của ta đây",
    "Cây bút thần Mã Lương",
    "Cáo và Quạ",
    "Chú bé chăn cừu",
    "Hai chú dê qua cầu",
    "Kiến và Ve Sầu",
    "Công chúa ngủ trong rừng",
    "Công chúa hạt đậu",
    "Hoàng tử Ếch",
    "Aladdin và cây đèn thần",
    "Jack và cây đậu thần",
    "Cậu bé người gỗ Pinocchio",
    "Chú mèo đi hia",
    "Cô bé tí hon Thumbelina",
    "Bác gấu đen và hai chú thỏ",
    "Cáo và chùm nho",
)

_COMPILATION_RE = re.compile(
    r"\b(?:tuyen tap|tong hop|lien khuc|playlist|full bo|tron bo|\d+\s+cau chuyen|\d+\s+truyen)\b"
)


@dataclass
class SeedResultItem:
    query: str
    story_id: str
    title: str
    channel: str
    series_key: str
    duration_sec: int
    size_bytes: int
    allowlisted: bool


@dataclass
class SeedSummary:
    target: int = 18
    downloaded: list[SeedResultItem] = field(default_factory=list)
    skipped_cached: list[str] = field(default_factory=list)
    skipped_series_cap: list[str] = field(default_factory=list)
    not_found: list[str] = field(default_factory=list)
    failed: list[str] = field(default_factory=list)


def _is_compilation_title(title: str) -> bool:
    return bool(_COMPILATION_RE.search(fold_vietnamese(title)))


def _title_matches_query(title: str, query: str) -> bool:
    q_tokens = meaningful_tokens(query)
    if not q_tokens:
        return False
    t_tokens = meaningful_tokens(title)
    overlap = len(q_tokens & t_tokens) / len(q_tokens)
    return overlap >= 0.6


async def _search_candidates(query: str, suffix: str, limit: int = 8) -> list[dict[str, Any]]:
    search_expr = f"ytsearch{limit}:{query.strip()} {suffix}"
    proc = await asyncio.create_subprocess_exec(
        "yt-dlp",
        "--dump-single-json",
        "--flat-playlist",
        "--no-warnings",
        "--skip-download",
        search_expr,
        stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.PIPE,
    )
    stdout, stderr = await asyncio.wait_for(proc.communicate(), timeout=30.0)
    if proc.returncode != 0:
        logger.warning("yt-dlp search failed for %r: %s", query, stderr.decode("utf-8", errors="replace")[:200])
        return []
    try:
        payload = json.loads(stdout.decode("utf-8", errors="replace"))
    except json.JSONDecodeError:
        return []
    entries = payload.get("entries") or []
    return [e for e in entries if isinstance(e, dict)]


async def seed_classic_stories(
    *,
    config: AppConfig,
    stories: list[str],
    target: int = 18,
    delay_sec: float = 1.5,
    dry_run: bool = False,
) -> SeedSummary:
    config.ensure_directories()
    storage = Storage(config.db_path)
    resolver = YouTubeSafeResolver(
        storage=storage,
        audio_dir=config.audio_cache_dir,
        stories_meta_dir=config.stories_meta_dir,
        tmp_dir=config.tmp_dir,
    )
    summary = SeedSummary(target=target)

    try:
        settings: ParentSettings = storage.get_settings()
        max_per_series = max(0, int(settings.max_episodes_per_series))
        series_counts: Counter[str] = Counter(count_series_episodes(storage.list_stories()))

        for query in stories:
            if len(summary.downloaded) >= target:
                break

            q_skey = extract_story_series_key(query)
            if q_skey and series_counts[q_skey] > 0:
                logger.info("Skip %r: series %r already cached (%d)", query, q_skey, series_counts[q_skey])
                summary.skipped_cached.append(query)
                continue

            if resolver.find_in_cache(query, settings) is not None:
                logger.info("Skip %r: already matched in local cache", query)
                summary.skipped_cached.append(query)
                continue

            ranked: list[tuple[float, bool, dict[str, Any]]] = []
            seen_ids: set[str] = set()
            for suffix in ("truyện cổ tích cho bé", "kể chuyện thiếu nhi"):
                entries = await _search_candidates(query, suffix, limit=8)
                for entry in entries:
                    vid = str(entry.get("id") or "").strip()
                    if not vid or vid in seen_ids:
                        continue
                    seen_ids.add(vid)

                    cand_title = str(entry.get("title") or "")
                    if _is_compilation_title(cand_title):
                        continue
                    if not _title_matches_query(cand_title, query):
                        continue

                    ok, _reason, is_allowlisted = is_safe_candidate(
                        entry,
                        blocked_keywords=settings.blocked_keywords,
                        allowed_channels=settings.allowed_channels,
                        strict_allowlist_only=settings.strict_allowlist_only,
                    )
                    if not ok:
                        continue
                    sc = score_candidate(entry, query, is_allowlisted)
                    ranked.append((sc, is_allowlisted, entry))
                if any(al for _, al, _ in ranked):
                    break

            ranked.sort(key=lambda tup: tup[0], reverse=True)
            if not ranked:
                logger.info("No safe matching candidate found for %r", query)
                summary.not_found.append(query)
                continue

            downloaded_this = False
            capped_this = False
            for _sc, is_allowlisted, candidate in ranked[:5]:
                video_id = str(candidate["id"]).strip()
                story_id = f"yt_{video_id}"
                existing = storage.get_story(story_id)
                existing_mp3 = config.audio_cache_dir / f"{story_id}.mp3"
                if existing and existing_mp3.is_file() and existing_mp3.stat().st_size > 0:
                    summary.skipped_cached.append(query)
                    downloaded_this = True
                    break

                cand_title = unicodedata.normalize("NFC", str(candidate.get("title") or query).strip())
                cand_ch = unicodedata.normalize(
                    "NFC",
                    str(candidate.get("channel") or candidate.get("uploader") or "").strip(),
                )
                cand_skey = extract_story_series_key(cand_title, channel=cand_ch) or story_id
                if max_per_series > 0 and series_counts[cand_skey] >= max_per_series:
                    capped_this = True
                    continue
                if series_counts[cand_skey] > 0:
                    # Variety seeding: avoid adding another episode of an already-cached series
                    continue

                if dry_run:
                    logger.info(
                        "[DRY-RUN] Would download %s (%s) allowlisted=%s series=%r: %s",
                        story_id,
                        cand_ch,
                        is_allowlisted,
                        cand_skey,
                        cand_title,
                    )
                    series_counts[cand_skey] += 1
                    summary.downloaded.append(
                        SeedResultItem(
                            query=query,
                            story_id=story_id,
                            title=cand_title,
                            channel=cand_ch,
                            series_key=cand_skey,
                            duration_sec=int(candidate.get("duration") or 0),
                            size_bytes=0,
                            allowlisted=is_allowlisted,
                        )
                    )
                    downloaded_this = True
                    break

                full_info = await resolver._fetch_video_info(video_id)
                meta = full_info or candidate
                ok, reason, deep_allowlisted = is_safe_candidate(
                    meta,
                    blocked_keywords=settings.blocked_keywords,
                    allowed_channels=settings.allowed_channels,
                    strict_allowlist_only=settings.strict_allowlist_only,
                )
                if not ok:
                    logger.info("Deep-rejected %s for %r: %s", video_id, query, reason)
                    continue

                title = unicodedata.normalize("NFC", str(meta.get("title") or cand_title).strip())
                channel = unicodedata.normalize(
                    "NFC",
                    str(meta.get("channel") or meta.get("uploader") or cand_ch or "").strip(),
                )
                if _is_compilation_title(title) or not _title_matches_query(title, query):
                    continue

                final_skey = extract_story_series_key(title, channel=channel) or story_id
                if max_per_series > 0 and series_counts[final_skey] >= max_per_series:
                    capped_this = True
                    continue
                if series_counts[final_skey] > 0:
                    continue

                try:
                    mp3_path = await resolver._download_and_transcode(
                        video_id=video_id,
                        story_id=story_id,
                    )
                except Exception as exc:
                    logger.warning("Download failed for %s (%r): %s", video_id, query, exc)
                    continue

                duration_sec = int(meta.get("duration") or candidate.get("duration") or 0)
                size_bytes = mp3_path.stat().st_size
                resolver._write_story_meta(
                    story_id=story_id,
                    video_id=video_id,
                    title=title,
                    channel=channel,
                    duration_sec=duration_sec,
                    query_hint=query,
                    size_bytes=size_bytes,
                )
                storage.upsert_story(
                    story_id=story_id,
                    youtube_id=video_id,
                    title=title,
                    channel=channel,
                    duration_sec=duration_sec,
                    query_hint=query,
                    file_path=str(mp3_path),
                    size_bytes=size_bytes,
                    mark_played=False,
                )
                series_counts[final_skey] += 1
                summary.downloaded.append(
                    SeedResultItem(
                        query=query,
                        story_id=story_id,
                        title=title,
                        channel=channel,
                        series_key=final_skey,
                        duration_sec=duration_sec,
                        size_bytes=size_bytes,
                        allowlisted=deep_allowlisted,
                    )
                )
                logger.info(
                    "[%d/%d] Seeded %s (%.2f MB, %ds, ch=%s, series=%s): %s",
                    len(summary.downloaded),
                    target,
                    story_id,
                    size_bytes / (1024 * 1024),
                    duration_sec,
                    channel,
                    final_skey,
                    title[:80],
                )
                downloaded_this = True
                if delay_sec > 0:
                    await asyncio.sleep(delay_sec)
                break

            if not downloaded_this:
                if capped_this:
                    summary.skipped_series_cap.append(query)
                else:
                    summary.failed.append(query)

        return summary
    finally:
        storage.close()


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Download classic fairy tales into Story Backend respecting safety filters & series cap."
    )
    parser.add_argument(
        "--target",
        type=int,
        default=18,
        help="Target number of newly downloaded stories (default: 18)",
    )
    parser.add_argument(
        "--delay",
        type=float,
        default=1.5,
        help="Delay in seconds between downloads (default: 1.5)",
    )
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="Search and validate candidates without downloading",
    )
    parser.add_argument(
        "--json-summary",
        action="store_true",
        help="Print JSON summary to stdout",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    args = build_parser().parse_args(argv)
    config = AppConfig.from_env()
    summary = asyncio.run(
        seed_classic_stories(
            config=config,
            stories=list(CLASSIC_STORIES),
            target=max(1, args.target),
            delay_sec=max(0.0, args.delay),
            dry_run=args.dry_run,
        )
    )
    if args.json_summary:
        payload = {
            "target": summary.target,
            "downloaded_count": len(summary.downloaded),
            "downloaded": [item.__dict__ for item in summary.downloaded],
            "skipped_cached": summary.skipped_cached,
            "skipped_series_cap": summary.skipped_series_cap,
            "not_found": summary.not_found,
            "failed": summary.failed,
        }
        print(json.dumps(payload, ensure_ascii=False, indent=2))
    else:
        print(f"\n=== Seed Classic Stories Summary (target={summary.target}) ===")
        print(f"Downloaded:        {len(summary.downloaded)}")
        for item in summary.downloaded:
            print(
                f"  + [{item.story_id}] ({item.duration_sec}s, {item.size_bytes/(1024*1024):.2f} MB) "
                f"[{item.channel}] {item.title}"
            )
        if summary.skipped_cached:
            print(f"Skipped (cached):  {len(summary.skipped_cached)} -> {', '.join(summary.skipped_cached)}")
        if summary.skipped_series_cap:
            print(f"Skipped (cap):     {len(summary.skipped_series_cap)} -> {', '.join(summary.skipped_series_cap)}")
        if summary.not_found:
            print(f"Not found:         {len(summary.not_found)} -> {', '.join(summary.not_found)}")
        if summary.failed:
            print(f"Failed:            {len(summary.failed)} -> {', '.join(summary.failed)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
