"""Safe YouTube fairy-tale resolver with local disk cache, allowlist, strict filter, and progressive MP3 transcode."""

from __future__ import annotations

import asyncio
import difflib
import json
import logging
import os
import re
import tempfile
import time
import unicodedata
import uuid
from pathlib import Path
from typing import Any, Callable, Optional
from urllib.parse import urlparse

from .models import CachedStoryItem, ParentSettings, StoryInfo
from .storage import Storage
from .streaming import ProgressiveMediaState

logger = logging.getLogger(__name__)

MIN_DURATION_SEC = 180   # 3 minutes (skip Shorts & clips)
MAX_DURATION_SEC = 1500  # 25 minutes (skip multi-hour compilations)
MIN_PROGRESSIVE_READY_BYTES = 24 * 1024  # 24 KB (~4s @ 48 kbps) before returning JSON to ESP32
YOUTUBE_ID_RE = re.compile(r"^[A-Za-z0-9_-]{6,20}$")
ALLOWED_MEDIA_HOST_SUFFIXES: tuple[str, ...] = (
    ".googlevideo.com",
    ".youtube.com",
    ".ytimg.com",
)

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


def _is_allowed_media_url(raw_url: str) -> bool:
    """Validate that a direct audio URL from yt-dlp points strictly to an HTTPS YouTube media host."""
    if not raw_url:
        return False
    parsed = urlparse(raw_url)
    if parsed.scheme != "https":
        return False
    host = (parsed.hostname or "").lower()
    if not host:
        return False
    return any(host.endswith(suffix) for suffix in ALLOWED_MEDIA_HOST_SUFFIXES)


def _format_ffmpeg_headers(headers: dict[str, Any] | None) -> str:
    if not isinstance(headers, dict):
        return ""
    lines: list[str] = []
    for k, v in headers.items():
        key = re.sub(r"[\r\n:]", "", str(k)).strip()
        val = re.sub(r"[\r\n]", "", str(v)).strip()
        if key and val:
            lines.append(f"{key}: {val}\r\n")
    return "".join(lines)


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
    """Resolves a Vietnamese fairy-tale query from local cache or safe progressive YouTube stream."""

    def __init__(
        self,
        *,
        storage: Storage,
        audio_dir: Path,
        stories_meta_dir: Path,
        tmp_dir: Path,
        ready_bytes: int = MIN_PROGRESSIVE_READY_BYTES,
    ) -> None:
        self.storage = storage
        self.audio_dir = audio_dir
        self.stories_meta_dir = stories_meta_dir
        self.tmp_dir = tmp_dir
        self.ready_bytes = ready_bytes
        for d in (self.audio_dir, self.stories_meta_dir, self.tmp_dir):
            d.mkdir(parents=True, exist_ok=True)
        self._download_locks: dict[str, asyncio.Lock] = {}
        self._active_jobs: dict[str, ProgressiveMediaState] = {}
        self._bg_tasks: dict[str, asyncio.Task[Any]] = {}
        # pending_id -> background resolve task for cache misses answered with a filler line.
        self._pending: dict[str, asyncio.Task[Optional[StoryInfo]]] = {}
        self._pending_story_ids: dict[str, str] = {}

    def _get_lock(self, key: str) -> asyncio.Lock:
        lock = self._download_locks.get(key)
        if lock is None:
            lock = asyncio.Lock()
            self._download_locks[key] = lock
        return lock

    def get_active_job(self, story_id: str) -> Optional[ProgressiveMediaState]:
        return self._active_jobs.get(story_id)

    def cleanup_orphan_parts(self) -> int:
        """Delete stale .mp3.part files left behind from a prior crash/restart."""
        removed = 0
        for part in self.audio_dir.glob("*.mp3.part"):
            story_id = part.name[: -len(".mp3.part")]
            if story_id in self._active_jobs:
                continue
            try:
                part.unlink()
                removed += 1
            except OSError:
                pass
        if removed:
            logger.info("Cleaned up %d orphan .mp3.part file(s)", removed)
        return removed

    def cancel_job(self, story_id: str) -> None:
        task = self._bg_tasks.pop(story_id, None)
        if task is not None and not task.done():
            task.cancel()
        job = self._active_jobs.pop(story_id, None)
        if job is not None:
            job.done = True
            job.error = "cancelled"
            job.ready_event.set()

    async def aclose(self) -> None:
        tasks = list(self._bg_tasks.values())
        for sid in list(self._bg_tasks.keys()):
            self.cancel_job(sid)
        if tasks:
            await asyncio.gather(*tasks, return_exceptions=True)

    def _has_playable_audio(self, story_id: str) -> bool:
        mp3_path = self.audio_dir / f"{story_id}.mp3"
        if mp3_path.is_file() and mp3_path.stat().st_size > 0:
            return True
        job = self._active_jobs.get(story_id)
        if job is not None and not job.done and job.part_path.is_file():
            return job.part_path.stat().st_size >= self.ready_bytes
        return False

    def _cached_episodes_for_series(self, series_key: str) -> list[CachedStoryItem]:
        """Return playable cached episodes belonging to ``series_key``."""
        if not series_key:
            return []
        from .story_selector import extract_story_series_key

        matched: list[CachedStoryItem] = []
        for item in self.storage.list_stories():
            if not self._has_playable_audio(item.id):
                continue
            if extract_story_series_key(item.title, channel=item.channel) == series_key:
                matched.append(item)
        return matched

    def _cache_eligible(self, item: CachedStoryItem, settings: ParentSettings) -> bool:
        if not self._has_playable_audio(item.id):
            return False
        if settings.strict_allowlist_only and not matches_allowlist(
            item.channel, "", settings.allowed_channels
        ):
            return False
        # Check blocked keywords in case parent added new ones
        title_lower = f"{item.title} {item.channel}".lower()
        return not _contains_blocked_keyword(
            title_lower, fold_vietnamese(title_lower), settings.blocked_keywords
        )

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
            if not self._cache_eligible(item, settings):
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

    def find_cached_story(
        self,
        query: str,
        settings: ParentSettings,
    ) -> Optional[CachedStoryItem]:
        """Cache-first lookup: direct fuzzy hit or a fuzzy *series* match, then rotate
        to the least-played cached episode of that series (never touches the network)."""
        from .story_selector import extract_story_series_key, fuzzy_title_score

        eligible = [it for it in self.storage.list_stories() if self._cache_eligible(it, settings)]
        if not eligible:
            return None
        by_series: dict[str, list[CachedStoryItem]] = {}
        for it in eligible:
            key = extract_story_series_key(it.title, channel=it.channel) or it.id
            by_series.setdefault(key, []).append(it)

        series_key = ""
        direct = self.find_in_cache(query, settings)
        if direct is not None:
            series_key = extract_story_series_key(direct.title, channel=direct.channel) or direct.id
        else:
            q_folded = fold_vietnamese(query)
            q_key = extract_story_series_key(query)
            if len(q_folded.split()) >= 2:
                best = 0.0
                for key in by_series:
                    score = max(fuzzy_title_score(q_folded, key), fuzzy_title_score(q_key, key))
                    if score >= 0.86 and score > best:
                        best, series_key = score, key
        if not series_key:
            return None
        episodes = by_series.get(series_key) or ([direct] if direct else [])
        episodes = sorted(episodes, key=lambda s: (s.play_count, s.last_played_at or "", s.id))
        return episodes[0] if episodes else direct

    def _played_story_info(self, item: CachedStoryItem) -> StoryInfo:
        updated = self.storage.mark_story_played(item.id) or item
        return StoryInfo(
            id=updated.id,
            title=updated.title,
            channel=updated.channel,
            duration_sec=updated.duration_sec,
            audio_url=updated.audio_url,
            cached=True,
            size_bytes=updated.size_bytes,
        )

    def resolve_cached_story(self, *, query: str, settings: ParentSettings) -> Optional[StoryInfo]:
        """Instant (local-only) resolution; marks the chosen episode as played."""
        clean_query = " ".join(query.strip().split())
        if not clean_query:
            return None
        item = self.find_cached_story(clean_query, settings)
        return self._played_story_info(item) if item else None

    def start_pending_resolve(
        self,
        *,
        query: str,
        settings: ParentSettings,
        on_resolved: Optional[Callable[[StoryInfo], Any]] = None,
    ) -> str:
        """Start a network resolve in the background; the device streams
        ``/api/story/pending/<id>.mp3`` which waits for it (after a filler line)."""
        pending_id = f"pq_{uuid.uuid4().hex[:16]}"

        async def _run() -> Optional[StoryInfo]:
            try:
                story = await self.resolve_story(query=query, settings=settings)
            except Exception as exc:  # noqa: BLE001
                logger.warning("Pending resolve %s failed for %r: %s", pending_id, query[:60], exc)
                return None
            if story is not None:
                self._pending_story_ids[pending_id] = story.id
                if on_resolved is not None:
                    # Fire-and-forget (e.g. title TTS warm-up): never delay the audio.
                    try:
                        maybe = on_resolved(story)
                        if asyncio.iscoroutine(maybe):
                            hook = asyncio.create_task(maybe)
                            self._bg_tasks[f"hook_{pending_id}"] = hook
                            hook.add_done_callback(
                                lambda _t, k=f"hook_{pending_id}": self._bg_tasks.pop(k, None)
                            )
                    except Exception as exc:  # noqa: BLE001
                        logger.debug("Pending on_resolved hook failed: %s", exc)
            return story

        self._pending[pending_id] = asyncio.create_task(_run(), name=f"pending_{pending_id}")
        while len(self._pending) > 32:
            oldest = next(iter(self._pending))
            task = self._pending.pop(oldest)
            if not task.done():
                self._pending[oldest] = task  # never drop a live resolve
                break
            self._pending_story_ids.pop(oldest, None)
        return pending_id

    def get_pending(self, pending_id: str) -> Optional["asyncio.Task[Optional[StoryInfo]]"]:
        return self._pending.get(pending_id)

    def real_story_id(self, story_id: Optional[str]) -> Optional[str]:
        """Map a pending id the device reports back onto the resolved story id."""
        if story_id and story_id in self._pending_story_ids:
            return self._pending_story_ids[story_id]
        return story_id

    async def _search_youtube(self, query: str) -> list[dict[str, Any]]:
        search_expr = f"ytsearch5:{query.strip()} kể chuyện cổ tích cho bé"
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
        """Fetch deep safety metadata AND direct audio stream URL for one selected video."""
        if not YOUTUBE_ID_RE.match(video_id):
            return None
        url = f"https://www.youtube.com/watch?v={video_id}"
        proc = await asyncio.create_subprocess_exec(
            "yt-dlp",
            "--dump-single-json",
            "--no-playlist",
            "--no-warnings",
            "--skip-download",
            "-f",
            "bestaudio[ext=m4a]/bestaudio/best",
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

    async def _run_ffmpeg_direct(
        self,
        *,
        direct_url: str,
        http_headers: dict[str, Any] | None,
        part_path: Path,
        job: ProgressiveMediaState,
    ) -> tuple[bool, str]:
        """Run 1-pass fast ffmpeg directly from validated HTTPS YouTube audio URL into ``part_path``."""
        cmd = ["ffmpeg", "-y", "-loglevel", "error"]
        hdr_str = _format_ffmpeg_headers(http_headers)
        if hdr_str:
            cmd.extend(["-headers", hdr_str])
        cmd.extend(
            [
                "-reconnect",
                "1",
                "-reconnect_streamed",
                "1",
                "-reconnect_delay_max",
                "2",
                "-i",
                direct_url,
                "-vn",
                "-ac",
                "1",
                "-ar",
                "24000",
                "-af",
                "dynaudnorm=f=150:g=15",
                "-c:a",
                "libmp3lame",
                "-b:a",
                "48k",
                "-write_xing",
                "0",
                "-flush_packets",
                "1",
                "-f",
                "mp3",
                str(part_path),
            ]
        )
        proc = await asyncio.create_subprocess_exec(
            *cmd,
            stdout=asyncio.subprocess.DEVNULL,
            stderr=asyncio.subprocess.PIPE,
        )

        async def _watch_readiness() -> None:
            while proc.returncode is None and not job.ready_event.is_set():
                try:
                    if part_path.is_file() and part_path.stat().st_size >= self.ready_bytes:
                        job.ready_event.set()
                        return
                except OSError:
                    pass
                await asyncio.sleep(0.05)

        watcher = asyncio.create_task(_watch_readiness())
        try:
            _, stderr = await asyncio.wait_for(proc.communicate(), timeout=180.0)
            if proc.returncode == 0 and part_path.is_file() and part_path.stat().st_size > 0:
                return True, ""
            return False, stderr.decode("utf-8", errors="replace").strip()[:300]
        except asyncio.CancelledError:
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            raise
        except Exception as exc:
            if proc.returncode is None:
                proc.kill()
                await proc.wait()
            return False, str(exc)
        finally:
            watcher.cancel()
            await asyncio.gather(watcher, return_exceptions=True)

    async def _run_ytdlp_pipe_ffmpeg(
        self,
        *,
        video_id: str,
        part_path: Path,
        job: ProgressiveMediaState,
    ) -> tuple[bool, str]:
        """Fallback pipeline: ``yt-dlp -o - | ffmpeg -i pipe:0`` writing progressively to ``part_path``."""
        url = f"https://www.youtube.com/watch?v={video_id}"
        read_fd, write_fd = os.pipe()
        dl_proc: Optional[asyncio.subprocess.Process] = None
        ff_proc: Optional[asyncio.subprocess.Process] = None
        try:
            dl_proc = await asyncio.create_subprocess_exec(
                "yt-dlp",
                "-f",
                "bestaudio[ext=m4a]/bestaudio/best",
                "--no-playlist",
                "--no-warnings",
                "--no-part",
                "-q",
                "-o",
                "-",
                "--",
                url,
                stdout=write_fd,
                stderr=asyncio.subprocess.PIPE,
            )
            os.close(write_fd)
            write_fd = -1

            ff_proc = await asyncio.create_subprocess_exec(
                "ffmpeg",
                "-y",
                "-loglevel",
                "error",
                "-i",
                "pipe:0",
                "-vn",
                "-ac",
                "1",
                "-ar",
                "24000",
                "-af",
                "dynaudnorm=f=150:g=15",
                "-c:a",
                "libmp3lame",
                "-b:a",
                "48k",
                "-write_xing",
                "0",
                "-flush_packets",
                "1",
                "-f",
                "mp3",
                str(part_path),
                stdin=read_fd,
                stdout=asyncio.subprocess.DEVNULL,
                stderr=asyncio.subprocess.PIPE,
            )
            os.close(read_fd)
            read_fd = -1

            async def _watch_readiness() -> None:
                while ff_proc.returncode is None and not job.ready_event.is_set():
                    try:
                        if part_path.is_file() and part_path.stat().st_size >= self.ready_bytes:
                            job.ready_event.set()
                            return
                    except OSError:
                        pass
                    await asyncio.sleep(0.05)

            watcher = asyncio.create_task(_watch_readiness())
            try:
                (_, dl_err), (_, ff_err) = await asyncio.wait_for(
                    asyncio.gather(dl_proc.communicate(), ff_proc.communicate()),
                    timeout=180.0,
                )
            finally:
                watcher.cancel()
                await asyncio.gather(watcher, return_exceptions=True)

            if ff_proc.returncode == 0 and part_path.is_file() and part_path.stat().st_size > 0:
                return True, ""
            err_msg = (
                ff_err.decode("utf-8", errors="replace").strip()
                or dl_err.decode("utf-8", errors="replace").strip()
            )
            return False, err_msg[:300]
        except asyncio.CancelledError:
            for p in (ff_proc, dl_proc):
                if p is not None and p.returncode is None:
                    p.kill()
                    await p.wait()
            raise
        except Exception as exc:
            for p in (ff_proc, dl_proc):
                if p is not None and p.returncode is None:
                    p.kill()
                    await p.wait()
            return False, str(exc)
        finally:
            if write_fd >= 0:
                os.close(write_fd)
            if read_fd >= 0:
                os.close(read_fd)

    async def _start_progressive_transcode(
        self,
        *,
        video_id: str,
        story_id: str,
        direct_url: str = "",
        http_headers: dict[str, Any] | None = None,
        on_complete: Optional[Callable[[Path], None]] = None,
        startup_timeout_sec: float = 35.0,
    ) -> tuple[Path, bool]:
        """Start background progressive transcode and return as soon as >=24 KB (or final .mp3) is ready.

        Returns ``(active_path, is_final)``.
        """
        if not YOUTUBE_ID_RE.match(video_id):
            raise ValueError("Invalid YouTube video ID")

        final_path = self.audio_dir / f"{story_id}.mp3"
        if final_path.is_file() and final_path.stat().st_size > 0:
            return final_path, True

        part_path = self.audio_dir / f"{story_id}.mp3.part"

        # If an active job is already running for this story_id, just wait for readiness.
        existing_job = self._active_jobs.get(story_id)
        if existing_job is not None and not existing_job.done:
            await asyncio.wait_for(existing_job.ready_event.wait(), timeout=startup_timeout_sec)
            if existing_job.error:
                raise RuntimeError(existing_job.error)
            if final_path.is_file() and final_path.stat().st_size > 0:
                return final_path, True
            if part_path.is_file() and part_path.stat().st_size > 0:
                return part_path, False
            raise RuntimeError("Active progressive transcode produced no audio")

        lock = self._get_lock(story_id)
        async with lock:
            if final_path.is_file() and final_path.stat().st_size > 0:
                return final_path, True

            if part_path.exists():
                try:
                    part_path.unlink()
                except OSError:
                    pass

            job = ProgressiveMediaState(
                story_id=story_id,
                part_path=part_path,
                final_path=final_path,
            )
            self._active_jobs[story_id] = job
            started_at = time.perf_counter()

            async def _bg_worker() -> None:
                try:
                    ok = False
                    err_msg = ""

                    if _is_allowed_media_url(direct_url):
                        ok, err_msg = await self._run_ffmpeg_direct(
                            direct_url=direct_url,
                            http_headers=http_headers,
                            part_path=part_path,
                            job=job,
                        )
                        if not ok and not job.ready_event.is_set():
                            logger.warning(
                                "Direct ffmpeg failed before readiness for %s (%s); falling back to yt-dlp pipe",
                                video_id,
                                err_msg[:160],
                            )
                            if part_path.exists():
                                try:
                                    part_path.unlink()
                                except OSError:
                                    pass
                            ok, err_msg = await self._run_ytdlp_pipe_ffmpeg(
                                video_id=video_id,
                                part_path=part_path,
                                job=job,
                            )
                    else:
                        ok, err_msg = await self._run_ytdlp_pipe_ffmpeg(
                            video_id=video_id,
                            part_path=part_path,
                            job=job,
                        )

                    if not ok or not part_path.is_file() or part_path.stat().st_size == 0:
                        job.error = err_msg or "Progressive transcode failed"
                        if part_path.exists():
                            try:
                                part_path.unlink()
                            except OSError:
                                pass
                        return

                    os.replace(str(part_path), str(final_path))
                    elapsed_ms = int((time.perf_counter() - started_at) * 1000)
                    logger.info(
                        "Progressive transcode finished %s (%d bytes in %d ms)",
                        story_id,
                        final_path.stat().st_size,
                        elapsed_ms,
                    )
                    if on_complete is not None:
                        try:
                            on_complete(final_path)
                        except Exception as cb_exc:
                            logger.warning("Post-transcode callback error for %s: %s", story_id, cb_exc)
                except asyncio.CancelledError:
                    job.error = "cancelled"
                    if part_path.exists():
                        try:
                            part_path.unlink()
                        except OSError:
                            pass
                    raise
                except Exception as exc:
                    job.error = str(exc)
                    logger.warning("Progressive transcode worker crashed for %s: %s", story_id, exc)
                    if part_path.exists():
                        try:
                            part_path.unlink()
                        except OSError:
                            pass
                finally:
                    job.done = True
                    job.ready_event.set()
                    self._bg_tasks.pop(story_id, None)
                    # Keep job reference cleared once finalized so completed files use pure Range 206
                    if self._active_jobs.get(story_id) is job:
                        self._active_jobs.pop(story_id, None)

            task = asyncio.create_task(_bg_worker(), name=f"transcode_{story_id}")
            self._bg_tasks[story_id] = task

        # Wait outside lock for first 24 KB (or fast completion)
        try:
            await asyncio.wait_for(job.ready_event.wait(), timeout=startup_timeout_sec)
        except asyncio.TimeoutError as exc:
            self.cancel_job(story_id)
            raise RuntimeError(f"Timed out waiting for initial audio bytes ({story_id})") from exc

        if job.error:
            raise RuntimeError(job.error)

        if final_path.is_file() and final_path.stat().st_size > 0:
            return final_path, True
        if part_path.is_file() and part_path.stat().st_size > 0:
            return part_path, False
        raise RuntimeError("Progressive transcode did not yield audio bytes")

    async def _download_and_transcode(
        self,
        *,
        video_id: str,
        story_id: str,
    ) -> Path:
        """Full blocking download + fast 1-pass transcode (used by batch scripts like import_channel.py)."""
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
                    "dynaudnorm=f=150:g=15",
                    "-c:a",
                    "libmp3lame",
                    "-b:a",
                    "48k",
                    "-write_xing",
                    "0",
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

    def _write_story_meta(
        self,
        *,
        story_id: str,
        video_id: str,
        title: str,
        channel: str,
        duration_sec: int,
        query_hint: str,
        size_bytes: int,
    ) -> None:
        story_meta_file = self.stories_meta_dir / f"{story_id}.json"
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

    async def resolve_story(
        self,
        *,
        query: str,
        settings: ParentSettings,
        allow_series_fallback: bool = True,
    ) -> Optional[StoryInfo]:
        """Resolve a fairy tale via Tier 1 local cache or Tier 2 safe progressive YouTube stream."""
        from .story_selector import extract_story_series_key

        clean_query = " ".join(query.strip().split())
        if not clean_query:
            return None

        # Tier 1: Local disk cache (direct or series match, least-played episode first)
        cached = self.find_cached_story(clean_query, settings)
        if cached:
            return self._played_story_info(cached)

        # Tier 2: Fast flat-playlist YouTube Search (ytsearch5)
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
        max_per_series = max(0, int(getattr(settings, "max_episodes_per_series", 3)))
        capped_fallback_episodes: list[CachedStoryItem] = []

        for _, candidate in safe_ranked[:5]:
            video_id = str(candidate["id"]).strip()
            story_id = f"yt_{video_id}"

            # Check if this exact YouTube ID is already cached or actively streaming
            existing = self.storage.get_story(story_id)
            if existing and self._has_playable_audio(story_id):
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

            # Enforce per-series episode cap before fetching/downloading new episodes
            cand_title = str(candidate.get("title") or "")
            cand_channel = str(candidate.get("channel") or candidate.get("uploader") or "")
            cand_series = extract_story_series_key(cand_title, channel=cand_channel)
            if max_per_series > 0 and cand_series:
                existing_eps = self._cached_episodes_for_series(cand_series)
                if len(existing_eps) >= max_per_series:
                    logger.info(
                        "Skipping download %s (%s): series %r already at cap (%d/%d)",
                        video_id,
                        cand_title[:80],
                        cand_series,
                        len(existing_eps),
                        max_per_series,
                    )
                    if not capped_fallback_episodes:
                        capped_fallback_episodes = existing_eps
                    continue

            # Single-video deep metadata + direct audio URL fetch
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

            title = str(meta_to_check.get("title") or candidate.get("title") or clean_query)
            channel = str(
                meta_to_check.get("channel")
                or meta_to_check.get("uploader")
                or candidate.get("channel")
                or candidate.get("uploader")
                or ""
            )

            # Re-verify series cap using full metadata title/channel before transcoding
            final_series = extract_story_series_key(title, channel=channel)
            if max_per_series > 0 and final_series:
                existing_eps = self._cached_episodes_for_series(final_series)
                if len(existing_eps) >= max_per_series:
                    logger.info(
                        "Skipping download %s (%s) after deep check: series %r already at cap (%d/%d)",
                        video_id,
                        title[:80],
                        final_series,
                        len(existing_eps),
                        max_per_series,
                    )
                    if not capped_fallback_episodes:
                        capped_fallback_episodes = existing_eps
                    continue

            duration_sec = int(meta_to_check.get("duration") or candidate.get("duration") or 0)
            direct_url = str((full_info or {}).get("url") or "")
            http_headers = (full_info or {}).get("http_headers")

            def _on_transcode_done(
                done_path: Path,
                *,
                _sid: str = story_id,
                _vid: str = video_id,
                _title: str = title,
                _ch: str = channel,
                _dur: int = duration_sec,
                _q: str = clean_query,
            ) -> None:
                final_size = done_path.stat().st_size if done_path.is_file() else 0
                self._write_story_meta(
                    story_id=_sid,
                    video_id=_vid,
                    title=_title,
                    channel=_ch,
                    duration_sec=_dur,
                    query_hint=_q,
                    size_bytes=final_size,
                )
                self.storage.update_story_size(_sid, final_size, file_path=str(done_path))

            try:
                active_path, _is_final = await self._start_progressive_transcode(
                    video_id=video_id,
                    story_id=story_id,
                    direct_url=direct_url,
                    http_headers=http_headers,
                    on_complete=_on_transcode_done,
                )
            except Exception as exc:
                logger.warning("Failed progressive transcode for %s: %s", video_id, exc)
                continue

            final_path = self.audio_dir / f"{story_id}.mp3"
            size_bytes = active_path.stat().st_size if active_path.is_file() else 0

            self._write_story_meta(
                story_id=story_id,
                video_id=video_id,
                title=title,
                channel=channel,
                duration_sec=duration_sec,
                query_hint=clean_query,
                size_bytes=size_bytes,
            )

            saved = self.storage.upsert_story(
                story_id=story_id,
                youtube_id=video_id,
                title=title,
                channel=channel,
                duration_sec=duration_sec,
                query_hint=clean_query,
                file_path=str(final_path),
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

        # If all matching candidates belonged to a series already at cap, serve an
        # existing cached episode (least-played first) for explicit requests instead of failing.
        if allow_series_fallback and capped_fallback_episodes:
            eligible: list[CachedStoryItem] = []
            for ep in capped_fallback_episodes:
                if settings.strict_allowlist_only and not matches_allowlist(
                    ep.channel, "", settings.allowed_channels
                ):
                    continue
                tl = f"{ep.title} {ep.channel}".lower()
                if _contains_blocked_keyword(tl, fold_vietnamese(tl), settings.blocked_keywords):
                    continue
                eligible.append(ep)
            if eligible:
                eligible.sort(key=lambda s: (s.play_count, s.last_played_at or "", s.id))
                chosen = self.storage.mark_story_played(eligible[0].id) or eligible[0]
                return StoryInfo(
                    id=chosen.id,
                    title=chosen.title,
                    channel=chosen.channel,
                    duration_sec=chosen.duration_sec,
                    audio_url=chosen.audio_url,
                    cached=True,
                    size_bytes=chosen.size_bytes,
                )

        return None
