"""Smart non-repeating story selection and title/series normalization."""

from __future__ import annotations

import random
import re
import unicodedata
from collections import defaultdict
from typing import Optional, Sequence

from .models import CachedStoryItem
from .youtube import fold_vietnamese

_PAREN_OR_BRACKET_RE = re.compile(r"\([^)]*\)|\[[^\]]*\]")
_SEGMENT_SPLIT_RE = re.compile(r"\s*[-–—]\s*")
_LEADING_HONORIFICS: tuple[str, ...] = (
    "co be ",
    "cong chua ",
    "hoang tu ",
    "nang ",
    "chang ",
    "cau be ",
    "truyen ",
    "chuyen ",
)
_GENERIC_SEGMENTS: set[str] = {
    "truyen co tich viet nam",
    "truyen co tich",
    "co tich viet nam",
    "co tich",
    "chuyen co tich",
    "chuyen co tich viet nam",
    "phim hoat hinh",
    "hoat hinh",
    "hoat hinh 4k",
    "hoat hinh 4k hd",
    "cau chuyen cua tre",
    "ke chuyen co tich",
    "ke chuyen",
    "ke be nghe",
    "truyen thieu nhi",
    "moi",
    "full",
    "4k hd",
}


def _canonicalize_folded_phrase(folded: str) -> str:
    """Canonicalize minor wording variants (e.g. 'cho soi' -> 'soi', '7' -> 'bay')."""
    text = f" {folded} "
    text = re.sub(r"\bcho soi\b", "soi", text)
    text = re.sub(r"\b7\b", "bay", text)
    return " ".join(text.split())


def _extract_meaningful_segments(title: str) -> list[str]:
    """Extract clean human-readable title segments without channel tags or filler noise."""
    nfc = unicodedata.normalize("NFC", title or "").strip()
    if not nfc:
        return []
    primary = nfc.split("|")[0].strip()
    primary = _PAREN_OR_BRACKET_RE.sub(" ", primary)
    raw_segments = [seg.strip(" -–—:;,.") for seg in _SEGMENT_SPLIT_RE.split(primary)]

    meaningful: list[str] = []
    for seg in raw_segments:
        if not seg:
            continue
        folded = fold_vietnamese(seg)
        if not folded or folded in _GENERIC_SEGMENTS:
            continue
        meaningful.append(" ".join(seg.split()))

    if meaningful:
        return meaningful
    fallback = " ".join(primary.split()).strip(" -–—:;,.")
    return [fallback] if fallback else []


def normalize_story_title(title: str) -> str:
    """Normalize a story title for exact/near-duplicate detection."""
    segments = _extract_meaningful_segments(title)
    if not segments:
        return ""
    joined = " ".join(segments)
    return _canonicalize_folded_phrase(fold_vietnamese(joined))


def extract_story_series_key(title: str) -> str:
    """Extract the canonical series/franchise key so episodes of one series don't cluster."""
    segments = _extract_meaningful_segments(title)
    if not segments:
        return ""
    first_folded = _canonicalize_folded_phrase(fold_vietnamese(segments[0]))
    for prefix in _LEADING_HONORIFICS:
        if first_folded.startswith(prefix):
            stripped = first_folded[len(prefix) :].strip()
            if len(stripped) >= 4:
                first_folded = stripped
                break
    return first_folded


def format_announcement_title(title: str, max_len: int = 64) -> str:
    """Format a clean, distinguishable Vietnamese title for Bé Thỏ's spoken intro."""
    segments = _extract_meaningful_segments(title)
    if not segments:
        return "cổ tích mới"
    clean = " - ".join(segments)
    if len(clean) <= max_len:
        return clean
    truncated = clean[:max_len].rsplit(" ", 1)[0].strip(" -–—:;,.")
    return truncated or clean[:max_len].strip()


def select_next_story(
    candidates: Sequence[CachedStoryItem],
    *,
    exclude_id: str = "",
    recent_history: Sequence[tuple[str, str]] = (),
    all_stories_by_id: Optional[dict[str, CachedStoryItem]] = None,
    rng: Optional[random.Random] = None,
) -> Optional[CachedStoryItem]:
    """Select the next cached story avoiding recent repeats, duplicates, and series clustering.

    Algorithm:
    1. Always exclude ``exclude_id``.
    2. Build a recent-play exclusion window of ``min(15, max(1, total // 2))`` distinct
       story IDs (and their normalized titles) from ``exclude_id`` + ``recent_history``.
    3. Build a series cooldown window of ``min(8, unique_series // 2)`` so multi-episode
       series (e.g., 30+ episodes of "Sói và bảy chú dê con") cannot dominate consecutive picks.
    4. Progressively relax constraints only when the catalog is too small to satisfy stricter tiers.
    5. Within the surviving pool, restrict to the least-played tier (minimum ``play_count``),
       balance uniformly across distinct series, prefer never-played items within a series,
       and pick randomly via ``random.choice``.
    """
    if not candidates:
        return None

    excl = (exclude_id or "").strip()
    story_map: dict[str, CachedStoryItem] = dict(all_stories_by_id or {})
    for item in candidates:
        story_map.setdefault(item.id, item)

    non_excluded = [c for c in candidates if not excl or c.id != excl]
    if not non_excluded:
        return None

    total = len(candidates)
    if excl and excl in story_map and all(c.id != excl for c in candidates):
        total += 1

    id_window = min(15, max(1, total // 2))

    # Build ordered distinct recent (story_id, title) list starting with exclude_id
    recent_entries: list[tuple[str, str]] = []
    seen_recent_ids: set[str] = set()

    def _push_recent(sid: str, title: str) -> None:
        clean_id = (sid or "").strip()
        if not clean_id or clean_id in seen_recent_ids:
            return
        seen_recent_ids.add(clean_id)
        resolved_title = title or (story_map[clean_id].title if clean_id in story_map else "")
        recent_entries.append((clean_id, resolved_title))

    if excl:
        excl_title = story_map[excl].title if excl in story_map else ""
        _push_recent(excl, excl_title)

    for sid, stitle in recent_history:
        if len(recent_entries) >= id_window:
            break
        _push_recent(sid, stitle)

    recent_ids: set[str] = {sid for sid, _ in recent_entries}
    recent_norm_titles: set[str] = {
        nt for _, t in recent_entries if (nt := normalize_story_title(t))
    }

    # Series cooldown window across distinct series in the available catalog
    unique_series = {
        skey for c in candidates if (skey := extract_story_series_key(c.title))
    }
    if excl and excl in story_map:
        excl_skey = extract_story_series_key(story_map[excl].title)
        if excl_skey:
            unique_series.add(excl_skey)

    series_window = min(8, len(unique_series) // 2) if len(unique_series) >= 2 else 0
    recent_series_keys: set[str] = set()
    if series_window > 0:
        for _, title in recent_entries[:series_window]:
            skey = extract_story_series_key(title)
            if skey:
                recent_series_keys.add(skey)

    immediate_series_keys: set[str] = set()
    for _, title in recent_entries[:2]:
        skey = extract_story_series_key(title)
        if skey:
            immediate_series_keys.add(skey)

    # Progressive relaxation tiers (strictest -> fallback)
    pool: list[CachedStoryItem] = []

    if series_window > 0:
        pool = [
            c
            for c in non_excluded
            if c.id not in recent_ids
            and normalize_story_title(c.title) not in recent_norm_titles
            and extract_story_series_key(c.title) not in recent_series_keys
        ]

    if not pool and immediate_series_keys:
        pool = [
            c
            for c in non_excluded
            if c.id not in recent_ids
            and normalize_story_title(c.title) not in recent_norm_titles
            and extract_story_series_key(c.title) not in immediate_series_keys
        ]

    if not pool:
        pool = [
            c
            for c in non_excluded
            if c.id not in recent_ids
            and normalize_story_title(c.title) not in recent_norm_titles
        ]

    if not pool:
        pool = [c for c in non_excluded if c.id not in recent_ids]

    if not pool:
        # Shrink recent window gradually if e.g. exclude_id + recent_history covered everything
        for k in range(len(recent_entries) - 1, 0, -1):
            smaller_ids = {sid for sid, _ in recent_entries[:k]}
            pool = [c for c in non_excluded if c.id not in smaller_ids]
            if pool:
                break

    if not pool:
        pool = non_excluded

    # Prefer least-played tier (minimum play_count), then balance across series and randomize
    min_play_count = min(c.play_count for c in pool)
    best_pool = [c for c in pool if c.play_count == min_play_count]

    by_series: dict[str, list[CachedStoryItem]] = defaultdict(list)
    for item in best_pool:
        skey = extract_story_series_key(item.title) or item.id
        by_series[skey].append(item)

    chooser = rng if rng is not None else random
    chosen_series_key = chooser.choice(list(by_series.keys()))
    series_items = by_series[chosen_series_key]

    never_played = [s for s in series_items if not s.last_played_at]
    final_bucket = never_played if never_played else series_items
    return chooser.choice(final_bucket)
