"""Safe YouTube fairy-tale resolver with local disk cache, allowlist, strict filter, and MP3 transcode."""

from __future__ import annotations

import asyncio
import difflib
import json
import logging
import os
import re
import tempfile
import unicodedata
from pathlib import Path
from typing import Any, Optional

from .models import CachedStoryItem, ParentSettings, StoryInfo
from .storage import Storage

logger = logging.getLogger(__name__)

MIN_DURATION_SEC = 180   # 3 minutes (skip Shorts & clips)
MAX_DURATION_SEC = 1500  # 25 minutes (skip multi-hour compilations)
YOUTUBE_ID_RE = re.compile(r"^[A-Za-z0-9_-]{6,20}$")

# Default safety blocklist (checked in addition to parent-configured blocked_keywords)
DEFAULT_BLOCKED_PHRASES: tuple[str, ...] = (
    "kinh dị",
    "truyện ma",
    "con ma",
    "ma quỷ",
    "ma ám",
    "máu me",
    "đánh nhau",
    "bạo lực",
    "giết người",
    "chết chóc",
    "review phim",
    "tóm tắt phim",
    "remix",
    "nhạc sàn",
    "nonstop",
    "18+",
    "cấm trẻ em",
    "horror",
    "scary",
    "creepypasta",
    "nsfw",
    "gore",
    "slender",
    "siren head",
    "huggy wuggy",
    "skibidi",
    "poppy playtime",
    "tiktok",
    "reaction",
    "asmr người lớn",
    "liên quân",
    "free fire",
    "minecraft",
    "roblox",
)

# Short exact-word block tokens (Unicode word-bounded so 'ma' won't match 'mã' or 'tấm cám')
DEFAULT_BLOCKED_EXACT_WORDS: tuple[str, ...] = (
    "ma",
    "quỷ",
    "dj",
    "scp",
)

STORY_STOPWORDS: set[str] = {
    "ke",
    "chuyen",
    "truyen",
    "co",
    "tich",
    "viet",
    "nam",
    "cho",
    "be",
    "nghe",
    "di",
    "nhe",
    "nha",
    "hay",
    "nhat",
    "thieu",
    "nhi",
    "qua",
    "tang",
    "cuoc",
    "song",
    "tap",
    "full",
    "audio",
    "mp3",
}


def fold_vietnamese(text: str) -> str:
    """Fold Vietnamese text into lowercase ASCII tokens for fuzzy matching."""
    replaced = text.replace("đ", "d").replace("Đ", "d")
    decomposed = unicodedata.normalize("NFKD", replaced)
    ascii_only = "".join(ch for ch in decomposed if not unicodedata.combining(ch))
    cleaned = re.sub(r"[^a-zA-Z0-9\s]", " ", ascii_only).lower()
    return " ".join(cleaned.split())


def meaningful_tokens(text: str) -> set[str]:
    tokens = set(fold_vietnamese(text).split())
    filtered = {tok for tok in tokens if tok not in STORY_STOPWORDS and len(tok) >= 2}
    return filtered or tokens


def matches_allowlist(channel: str, uploader: str, allowed_channels: list[str]) -> bool:
    if not allowed_channels:
        return False
    haystacks = [fold_vietnamese(channel or ""), fold_vietnamese(uploader or "")]
    for allowed in allowed_channels:
        needle = fold_vietnamese(allowed)
        if not needle:
            continue
        if any(needle in h or (h and h in needle) for h in haystacks if h):
            return True
    return False


def _contains_blocked_keyword(
    text_lower: str,
    text_folded: str,
    blocked_keywords: list[str],
) -> Optional[str]:
    for word in DEFAULT_BLOCKED_EXACT_WORDS:
        pattern = rf"(?<!\w){re.escape(word)}(?!\w)"
        if re.search(pattern, text_lower, flags=re.UNICODE):
            return word

    all_phrases = list(DEFAULT_BLOCKED_PHRASES) + [kw.strip() for kw in blocked_keywords if kw.strip()]
    for phrase in all_phrases:
        p_lower = phrase.lower()
        p_folded = fold_vietnamese(phrase)
        if len(p_lower) <= 3:
            pattern = rf"(?<!\w){re.escape(p_lower)}(?!\w)"
            if re.search(pattern, text_lower, flags=re.UNICODE):
                return phrase
        else:
            if p_lower in text_lower:
                return phrase
            # Also match folded form for multi-word or long keywords using word
            # boundaries so 'kinh di' does not match 'kinh dien' (kinh điển)
            # and 'con ma' does not match 'con may' (dê con - máy...).
            if len(p_folded) >= 5:
                pattern = rf"(?<!\w){re.escape(p_folded)}(?!\w)"
                if re.search(pattern, text_folded):
                    return phrase
    return None


def is_safe_candidate(
    entry: dict[str, Any],
    *,
    blocked_keywords: list[str],
    allowed_channels: list[str],
    strict_allowlist_only: bool,
) -> tuple[bool, str, bool]:
    """Validate a YouTube metadata dict.

    Returns (is_safe, reason, is_allowlisted).
    """
    video_id = str(entry.get("id") or "").strip()
    if not YOUTUBE_ID_RE.match(video_id):
        return False, "invalid_video_id", False

    if entry.get("is_live") is True:
        return False, "is_live", False
    live_status = str(entry.get("live_status") or "").lower()
    if live_status in {"is_live", "is_upcoming", "post_live"}:
        return False, f"live_status:{live_status}", False

    age_limit = entry.get("age_limit")
    if isinstance(age_limit, (int, float)) and age_limit > 0:
        return False, f"age_limit:{age_limit}", False

    duration = entry.get("duration")
    if not isinstance(duration, (int, float)):
        return False, "missing_duration", False
    if duration < MIN_DURATION_SEC:
        return False, f"too_short:{duration}", False
    if duration > MAX_DURATION_SEC:
        return False, f"too_long:{duration}", False

    title = str(entry.get("title") or "")
    description = str(entry.get("description") or "")[:600]
    channel = str(entry.get("channel") or "")
    uploader = str(entry.get("uploader") or "")
    tags = entry.get("tags") or []
    tags_str = " ".join(str(t) for t in tags[:20]) if isinstance(tags, list) else ""

    combined_raw = " ".join([title, channel, uploader, tags_str, description])
    combined_lower = combined_raw.lower()
    combined_folded = fold_vietnamese(combined_raw)

    hit = _contains_blocked_keyword(combined_lower, combined_folded, blocked_keywords)
    if hit:
        return False, f"blocked_keyword:{hit}", False

    is_allowlisted = matches_allowlist(channel, uploader, allowed_channels)
    if strict_allowlist_only and not is_allowlisted:
        return False, "not_in_allowlist", False

    return True, "ok", is_allowlisted


def score_candidate(entry: dict[str, Any], query: str, is_allowlisted: bool) -> float:
    """Rank safe candidates, prioritizing allowlisted fairy-tale channels and query match."""
    score = 0.0
    if is_allowlisted:
        score += 100.0

    title_folded = fold_vietnamese(str(entry.get("title") or ""))
    q_tokens = meaningful_tokens(query)
    t_tokens = meaningful_tokens(title_folded)
    if q_tokens:
        overlap = len(q_tokens & t_tokens) / len(q_tokens)
        score += overlap * 40.0

    for bonus_kw in ("co tich", "ke chuyen", "truyen", "thieu nhi", "cho be"):
        if bonus_kw in title_folded:
            score += 4.0

    duration = float(entry.get("duration") or 0)
    if 240 <= duration <= 900:
        score += 6.0

    return score


class YouTubeSafeResolver:
    """Resolves a Vietnamese fairy-tale query from local cache or safe YouTube search."""

    def __init__(
        self,
        *,
        storage: Storage,
        audio_dir: Path,
        stories_meta_dir: Path,
        tmp_dir: Path,
    ) -> None:
        self.storage = storage
        self.audio_dir = audio_dir
        self.stories_meta_dir = stories_meta_dir
        self.tmp_dir = tmp_dir
        for d in (self.audio_dir, self.stories_meta_dir, self.tmp_dir):
            d.mkdir(parents=True, exist_ok=True)
        self._download_locks: dict[str, asyncio.Lock] = {}

    def _get_lock(self, key: str) -> asyncio.Lock:
        lock = self._download_locks.get(key)
        if lock is None:
            lock = asyncio.Lock()
            self._download_locks[key] = lock
        return lock

    def find_in_cache(
        self,
        query: str,
        settings: ParentSettings,
    ) -> Optional[CachedStoryItem]:
        """Tier 1: Fuzzy-match query against locally cached stories on disk."""
        q_folded = fold_vietnamese(query)
        q_tokens = meaningful_tokens(query)
        if not q_folded or not q_tokens:
            return None

        best_item: Optional[CachedStoryItem] = None
        best_score = 0.0

        for item in self.storage.list_stories():
            mp3_path = self.audio_dir / f"{item.id}.mp3"
            if not mp3_path.is_file() or mp3_path.stat().st_size == 0:
                continue

            if settings.strict_allowlist_only and not matches_allowlist(
                item.channel, "", settings.allowed_channels
            ):
                continue

            # Check blocked keywords in case parent added new ones
            title_lower = f"{item.title} {item.channel}".lower()
            if _contains_blocked_keyword(
                title_lower, fold_vietnamese(title_lower), settings.blocked_keywords
            ):
                continue

            candidate_text = f"{item.title} {item.query_hint}"
            c_folded = fold_vietnamese(candidate_text)
            c_tokens = meaningful_tokens(candidate_text)

            token_overlap = len(q_tokens & c_tokens) / max(1, len(q_tokens))
            ratio = difflib.SequenceMatcher(None, q_folded, fold_vietnamese(item.title)).ratio()
            contains_full = 1.0 if q_folded in c_folded else 0.0

            combined = max(contains_full, token_overlap * 0.85 + ratio * 0.15, ratio)
            if matches_allowlist(item.channel, "", settings.allowed_channels):
                combined += 0.05

            if combined >= 0.72 and combined > best_score:
                best_score = combined
                best_item = item

        return best_item

    async def _search_youtube(self, query: str) -> list[dict[str, Any]]:
        search_expr = f"ytsearch6:{query.strip()} kể chuyện cổ tích cho bé"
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
        stdout, stderr = await asyncio.wait_for(proc.communicate(), timeout=25.0)
        if proc.returncode != 0:
            err = stderr.decode("utf-8", errors="replace").strip()
            logger.warning("yt-dlp search failed: %s", err[:300])
            return []
        try:
            payload = json.loads(stdout.decode("utf-8", errors="replace"))
        except json.JSONDecodeError:
            return []
        entries = payload.get("entries") or []
        return [e for e in entries if isinstance(e, dict)]

    async def _fetch_video_info(self, video_id: str) -> Optional[dict[str, Any]]:
        if not YOUTUBE_ID_RE.match(video_id):
            return None
        url = f"https://www.youtube.com/watch?v={video_id}"
        proc = await asyncio.create_subprocess_exec(
            "yt-dlp",
            "--dump-single-json",
            "--no-playlist",
            "--no-warnings",
            "--skip-download",
            "--",
            url,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.PIPE,
        )
        stdout, stderr = await asyncio.wait_for(proc.communicate(), timeout=20.0)
        if proc.returncode != 0:
            logger.warning(
                "yt-dlp info fetch failed for %s: %s",
                video_id,
                stderr.decode("utf-8", errors="replace")[:200],
            )
            return None
        try:
            return json.loads(stdout.decode("utf-8", errors="replace"))
        except json.JSONDecodeError:
            return None

    async def _download_and_transcode(
        self,
        *,
        video_id: str,
        story_id: str,
    ) -> Path:
        if not YOUTUBE_ID_RE.match(video_id):
            raise ValueError("Invalid YouTube video ID")

        final_path = self.audio_dir / f"{story_id}.mp3"
        if final_path.is_file() and final_path.stat().st_size > 0:
            return final_path

        lock = self._get_lock(story_id)
        async with lock:
            if final_path.is_file() and final_path.stat().st_size > 0:
                return final_path

            work_dir = Path(tempfile.mkdtemp(prefix=f"yt_{story_id}_", dir=str(self.tmp_dir)))
            tmp_mp3 = work_dir / f"{story_id}.mp3"
            out_template = str(work_dir / "source.%(ext)s")
            url = f"https://www.youtube.com/watch?v={video_id}"

            try:
                dl_proc = await asyncio.create_subprocess_exec(
                    "yt-dlp",
                    "-f",
                    "bestaudio[ext=m4a]/bestaudio/best",
                    "--no-playlist",
                    "--no-warnings",
                    "--max-filesize",
                    "60M",
                    "-o",
                    out_template,
                    "--",
                    url,
                    stdout=asyncio.subprocess.PIPE,
                    stderr=asyncio.subprocess.PIPE,
                )
                _, dl_err = await asyncio.wait_for(dl_proc.communicate(), timeout=90.0)
                if dl_proc.returncode != 0:
                    raise RuntimeError(
                        f"yt-dlp download failed: {dl_err.decode('utf-8', errors='replace')[:300]}"
                    )

                sources = [
                    p
                    for p in work_dir.iterdir()
                    if p.is_file() and p.name.startswith("source.") and not p.name.endswith(".part")
                ]
                if not sources:
                    raise RuntimeError("yt-dlp did not produce an audio file")
                source_file = sources[0]

                ff_proc = await asyncio.create_subprocess_exec(
                    "ffmpeg",
                    "-y",
                    "-loglevel",
                    "error",
                    "-i",
                    str(source_file),
                    "-vn",
                    "-ac",
                    "1",
                    "-ar",
                    "24000",
                    "-af",
                    "loudnorm=I=-16:TP=-1.5:LRA=11",
                    "-c:a",
                    "libmp3lame",
                    "-b:a",
                    "48k",
                    str(tmp_mp3),
                    stdout=asyncio.subprocess.PIPE,
                    stderr=asyncio.subprocess.PIPE,
                )
                _, ff_err = await asyncio.wait_for(ff_proc.communicate(), timeout=120.0)
                if ff_proc.returncode != 0 or not tmp_mp3.is_file() or tmp_mp3.stat().st_size == 0:
                    raise RuntimeError(
                        f"ffmpeg transcode failed: {ff_err.decode('utf-8', errors='replace')[:300]}"
                    )

                os.replace(str(tmp_mp3), str(final_path))
                return final_path
            finally:
                for child in work_dir.iterdir():
                    try:
                        child.unlink()
                    except OSError:
                        pass
                try:
                    work_dir.rmdir()
                except OSError:
                    pass

    async def resolve_story(
        self,
        *,
        query: str,
        settings: ParentSettings,
    ) -> Optional[StoryInfo]:
        """Resolve a fairy tale via Tier 1 local cache or Tier 2 safe YouTube search."""
        clean_query = " ".join(query.strip().split())
        if not clean_query:
            return None

        # Tier 1: Local disk cache
        cached = self.find_in_cache(clean_query, settings)
        if cached:
            updated = self.storage.mark_story_played(cached.id) or cached
            return StoryInfo(
                id=updated.id,
                title=updated.title,
                channel=updated.channel,
                duration_sec=updated.duration_sec,
                audio_url=updated.audio_url,
                cached=True,
                size_bytes=updated.size_bytes,
            )

        # Tier 2: Safe YouTube Search
        entries = await self._search_youtube(clean_query)
        safe_ranked: list[tuple[float, dict[str, Any]]] = []
        for entry in entries:
            ok, reason, is_allowlisted = is_safe_candidate(
                entry,
                blocked_keywords=settings.blocked_keywords,
                allowed_channels=settings.allowed_channels,
                strict_allowlist_only=settings.strict_allowlist_only,
            )
            if not ok:
                logger.info("Filtered candidate %s: %s", entry.get("id"), reason)
                continue
            safe_ranked.append((score_candidate(entry, clean_query, is_allowlisted), entry))

        safe_ranked.sort(key=lambda pair: pair[0], reverse=True)

        for _, candidate in safe_ranked[:3]:
            video_id = str(candidate["id"]).strip()
            story_id = f"yt_{video_id}"

            # Check if this exact YouTube ID is already cached
            existing = self.storage.get_story(story_id)
            existing_mp3 = self.audio_dir / f"{story_id}.mp3"
            if existing and existing_mp3.is_file() and existing_mp3.stat().st_size > 0:
                updated = self.storage.mark_story_played(story_id) or existing
                return StoryInfo(
                    id=updated.id,
                    title=updated.title,
                    channel=updated.channel,
                    duration_sec=updated.duration_sec,
                    audio_url=updated.audio_url,
                    cached=True,
                    size_bytes=updated.size_bytes,
                )

            # Deep metadata check (catches age_limit, full description, tags)
            full_info = await self._fetch_video_info(video_id)
            meta_to_check = full_info or candidate
            ok, reason, _ = is_safe_candidate(
                meta_to_check,
                blocked_keywords=settings.blocked_keywords,
                allowed_channels=settings.allowed_channels,
                strict_allowlist_only=settings.strict_allowlist_only,
            )
            if not ok:
                logger.info("Rejected candidate %s on deep check: %s", video_id, reason)
                continue

            try:
                mp3_path = await self._download_and_transcode(
                    video_id=video_id,
                    story_id=story_id,
                )
            except Exception as exc:
                logger.warning("Failed downloading/transcoding %s: %s", video_id, exc)
                continue

            title = str(meta_to_check.get("title") or candidate.get("title") or clean_query)
            channel = str(
                meta_to_check.get("channel")
                or meta_to_check.get("uploader")
                or candidate.get("channel")
                or candidate.get("uploader")
                or ""
            )
            duration_sec = int(meta_to_check.get("duration") or candidate.get("duration") or 0)
            size_bytes = mp3_path.stat().st_size

            # Save story metadata snapshot under /data/cache/stories/<id>.json
            story_meta_file = self.stories_meta_dir / f"{story_id}.json"
            story_meta_file.write_text(
                json.dumps(
                    {
                        "id": story_id,
                        "youtube_id": video_id,
                        "title": title,
                        "channel": channel,
                        "duration_sec": duration_sec,
                        "query_hint": clean_query,
                        "size_bytes": size_bytes,
                    },
                    ensure_ascii=False,
                    indent=2,
                ),
                encoding="utf-8",
            )

            saved = self.storage.upsert_story(
                story_id=story_id,
                youtube_id=video_id,
                title=title,
                channel=channel,
                duration_sec=duration_sec,
                query_hint=clean_query,
                file_path=str(mp3_path),
                size_bytes=size_bytes,
            )
            return StoryInfo(
                id=saved.id,
                title=saved.title,
                channel=saved.channel,
                duration_sec=saved.duration_sec,
                audio_url=saved.audio_url,
                cached=False,
                size_bytes=saved.size_bytes,
            )

        return None
