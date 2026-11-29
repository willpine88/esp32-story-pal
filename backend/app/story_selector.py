"""Smart non-repeating story selection and title/series normalization."""

from __future__ import annotations

import random
import re
import unicodedata
from collections import defaultdict
from typing import Optional, Sequence

from .models import CachedStoryItem
from .youtube import fold_vietnamese

_PIPE_SPLIT_RE = re.compile(r"[|┃│｜¦]")
_PAREN_OR_BRACKET_RE = re.compile(r"\([^)]*\)|\[[^\]]*\]")
_SEGMENT_SPLIT_RE = re.compile(r"\s*[-–—]\s*|\s*:\s+")
_EPISODE_COUNT_SEGMENT_RE = re.compile(r"^(?:\d+\s+cau\s+chuyen|tap\s+\d+|phan\s+\d+)$")
_INLINE_SERIES_NOISE_RE = re.compile(
    r"\b(?:\d+\s+cau\s+chuyen|tap\s+\d+|phan\s+\d+)\b|\s+(?:moi|new|full)$"
)
_LEADING_HONORIFICS: tuple[str, ...] = (
    "ke chuyen co tich viet nam ",
    "truyen co tich viet nam ",
    "chuyen co tich viet nam ",
    "ke chuyen co tich ",
    "truyen co tich ",
    "chuyen co tich ",
    "truyen dan gian ",
    "co tich viet nam ",
    "ke chuyen cho be ",
    "ke be nghe ",
    "ke chuyen ",
    "co tich ",
    "truyen ",
    "chuyen ",
    "co be ",
    "cong chua ",
    "hoang tu ",
    "nang ",
    "chang ",
    "cau be ",
    "chu be ",
)
_SERIES_ALIASES: dict[str, str] = {
    "bach tuyet va bay chu lun": "bach tuyet",
    "cay khe": "an khe tra vang",
    "su tich trai dua hau": "su tich dua hau",
}
_GENERIC_SEGMENTS: set[str] = {
    "truyen co tich viet nam",
    "truyen co tich",
    "truyen co tich thieu nhi",
    "truyen dan gian viet nam",
    "truyen dan gian",
    "truyen ke hay nhat cho be",
    "co tich viet nam",
    "co tich",
    "chuyen co tich",
    "chuyen co tich viet nam",
    "phim hoat hinh",
    "phim hoat hinh viet nam",
    "hoat hinh",
    "hoat hinh cho be",
    "hoat hinh 4k",
    "hoat hinh 4k hd",
    "cau chuyen cua tre",
    "ke chuyen co tich",
    "ke chuyen co tich co hinh",
    "ke chuyen",
    "ke be nghe",
    "truyen thieu nhi",
    "qua tang cuoc song",
    "khoanh khac ky dieu",
    "mien co tich",
    "moi",
    "new",
    "full",
    "4k hd",
}


def _canonicalize_folded_phrase(folded: str) -> str:
    """Canonicalize minor wording variants (e.g. 'cho soi' -> 'soi', '7' -> 'bay')."""
    text = f" {folded} "
    text = re.sub(r"\bcho soi\b", "soi", text)
    text = re.sub(r"\b7\b", "bay", text)
    return " ".join(text.split())


def _is_channel_segment(folded_seg: str, channel: str) -> bool:
    if not folded_seg or not channel:
        return False
    ch_primary = _PIPE_SPLIT_RE.split(channel, maxsplit=1)[0].strip()
    ch_first = _SEGMENT_SPLIT_RE.split(ch_primary, maxsplit=1)[0].strip()
    for ch_variant in (channel, ch_primary, ch_first):
        ch_folded = fold_vietnamese(ch_variant)
        if ch_folded and len(ch_folded) >= 4 and folded_seg == ch_folded:
            return True
    return False


def _extract_meaningful_segments(title: str, channel: str = "") -> list[str]:
    """Extract clean human-readable title segments without channel tags or filler noise."""
    nfc = unicodedata.normalize("NFC", title or "").strip()
    if not nfc:
        return []
    primary = _PIPE_SPLIT_RE.split(nfc, maxsplit=1)[0].strip()
    primary = _PAREN_OR_BRACKET_RE.sub(" ", primary)
    raw_segments = [seg.strip(" -–—:;,.") for seg in _SEGMENT_SPLIT_RE.split(primary)]

    meaningful: list[str] = []
    for seg in raw_segments:
        if not seg:
            continue
        folded = fold_vietnamese(seg)
        if not folded or folded in _GENERIC_SEGMENTS:
            continue
        if _is_channel_segment(folded, channel):
            continue
        meaningful.append(" ".join(seg.split()))

    if meaningful:
        return meaningful
    fallback = " ".join(primary.split()).strip(" -–—:;,.")
    return [fallback] if fallback else []


def normalize_story_title(title: str, channel: str = "") -> str:
    """Normalize a story title for exact/near-duplicate detection."""
    segments = _extract_meaningful_segments(title, channel=channel)
    if not segments:
        return ""
    joined = " ".join(segments)
    return _canonicalize_folded_phrase(fold_vietnamese(joined))


def extract_story_series_key(title: str, channel: str = "") -> str:
    """Extract the canonical series/franchise key so episodes of one series group together."""
    segments = _extract_meaningful_segments(title, channel=channel)
    if not segments:
        return ""

    chosen_folded = ""
    for seg in segments:
        folded = _canonicalize_folded_phrase(fold_vietnamese(seg))
        if not folded or _EPISODE_COUNT_SEGMENT_RE.match(folded):
            continue
        cleaned = " ".join(_INLINE_SERIES_NOISE_RE.sub(" ", folded).split())
        if cleaned:
            chosen_folded = cleaned
            break

    if not chosen_folded:
        chosen_folded = _canonicalize_folded_phrase(fold_vietnamese(segments[0]))

    changed = True
    while changed:
        changed = False
        for prefix in _LEADING_HONORIFICS:
            if chosen_folded.startswith(prefix):
                stripped = chosen_folded[len(prefix) :].strip()
                if len(stripped) >= 4:
                    chosen_folded = stripped
                    changed = True
                    break

    return _SERIES_ALIASES.get(chosen_folded, chosen_folded)


def format_announcement_title(title: str, max_len: int = 64, channel: str = "") -> str:
    """Format a clean, distinguishable Vietnamese title for Bé Thỏ's spoken intro."""
    segments = _extract_meaningful_segments(title, channel=channel)
    if not segments:
        return "cổ tích mới"
    clean = " - ".join(segments)
    if len(clean) <= max_len:
        return clean
    truncated = clean[:max_len].rsplit(" ", 1)[0].strip(" -–—:;,.")
    return truncated or clean[:max_len].strip()


def group_stories_by_series(
    stories: Sequence[CachedStoryItem],
) -> dict[str, list[CachedStoryItem]]:
    """Group stories by canonical series key (falling back to story ID if empty)."""
    grouped: dict[str, list[CachedStoryItem]] = defaultdict(list)
    for item in stories:
        skey = extract_story_series_key(item.title, channel=item.channel) or item.id
        grouped[skey].append(item)
    return dict(grouped)


def count_series_episodes(stories: Sequence[CachedStoryItem]) -> dict[str, int]:
    """Return {series_key: episode_count} for the given stories."""
    return {skey: len(items) for skey, items in group_stories_by_series(stories).items()}


def plan_series_cap_pruning(
    stories: Sequence[CachedStoryItem],
    max_episodes_per_series: int,
) -> tuple[list[CachedStoryItem], list[CachedStoryItem]]:
    """Split stories into (kept, to_remove) enforcing max_episodes_per_series.

    Keeps the top ``max_episodes_per_series`` most-played episodes per series
    (tie-breaker: newest ``created_at``, then ``last_played_at``, then ``id``).
    When ``max_episodes_per_series <= 0``, no stories are removed.
    """
    if max_episodes_per_series <= 0:
        return list(stories), []

    kept: list[CachedStoryItem] = []
    to_remove: list[CachedStoryItem] = []
    for _skey, items in group_stories_by_series(stories).items():
        if len(items) <= max_episodes_per_series:
            kept.extend(items)
            continue
        ranked = sorted(
            items,
            key=lambda s: (
                int(s.play_count),
                s.created_at or "",
                s.last_played_at or "",
                s.id,
            ),
            reverse=True,
        )
        kept.extend(ranked[:max_episodes_per_series])
        to_remove.extend(ranked[max_episodes_per_series:])
    return kept, to_remove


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
       series cannot dominate consecutive picks.
    4. Progressively relax constraints only when the catalog is too small to satisfy stricter tiers.
    5. Within the surviving pool, group by series key FIRST and choose a series uniformly at
       random (so multi-episode series and standalone stories have equal weight), then inside
       the chosen series pick a least-played episode (minimum ``play_count``, preferring
       never-played items, random tie-break).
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

    # Build ordered distinct recent (story_id, title, channel) list starting with exclude_id
    recent_entries: list[tuple[str, str, str]] = []
    seen_recent_ids: set[str] = set()

    def _push_recent(sid: str, title: str) -> None:
        clean_id = (sid or "").strip()
        if not clean_id or clean_id in seen_recent_ids:
            return
        seen_recent_ids.add(clean_id)
        item = story_map.get(clean_id)
        resolved_title = title or (item.title if item else "")
        resolved_channel = item.channel if item else ""
        recent_entries.append((clean_id, resolved_title, resolved_channel))

    if excl:
        excl_title = story_map[excl].title if excl in story_map else ""
        _push_recent(excl, excl_title)

    for sid, stitle in recent_history:
        if len(recent_entries) >= id_window:
            break
        _push_recent(sid, stitle)

    recent_ids: set[str] = {sid for sid, _, _ in recent_entries}
    recent_norm_titles: set[str] = {
        nt for _, t, ch in recent_entries if (nt := normalize_story_title(t, channel=ch))
    }

    # Series cooldown window across distinct series in the available catalog
    unique_series = {
        skey
        for c in candidates
        if (skey := extract_story_series_key(c.title, channel=c.channel))
    }
    if excl and excl in story_map:
        excl_item = story_map[excl]
        excl_skey = extract_story_series_key(excl_item.title, channel=excl_item.channel)
        if excl_skey:
            unique_series.add(excl_skey)

    series_window = min(8, len(unique_series) // 2) if len(unique_series) >= 2 else 0
    recent_series_keys: set[str] = set()
    if series_window > 0:
        for _, title, ch in recent_entries[:series_window]:
            skey = extract_story_series_key(title, channel=ch)
            if skey:
                recent_series_keys.add(skey)

    immediate_series_keys: set[str] = set()
    for _, title, ch in recent_entries[:2]:
        skey = extract_story_series_key(title, channel=ch)
        if skey:
            immediate_series_keys.add(skey)

    # Progressive relaxation tiers (strictest -> fallback)
    pool: list[CachedStoryItem] = []

    if series_window > 0:
        pool = [
            c
            for c in non_excluded
            if c.id not in recent_ids
            and normalize_story_title(c.title, channel=c.channel) not in recent_norm_titles
            and extract_story_series_key(c.title, channel=c.channel) not in recent_series_keys
        ]

    if not pool and immediate_series_keys:
        pool = [
            c
            for c in non_excluded
            if c.id not in recent_ids
            and normalize_story_title(c.title, channel=c.channel) not in recent_norm_titles
            and extract_story_series_key(c.title, channel=c.channel) not in immediate_series_keys
        ]

    if not pool:
        pool = [
            c
            for c in non_excluded
            if c.id not in recent_ids
            and normalize_story_title(c.title, channel=c.channel) not in recent_norm_titles
        ]

    if not pool:
        pool = [c for c in non_excluded if c.id not in recent_ids]

    if not pool:
        # Shrink recent window gradually if e.g. exclude_id + recent_history covered everything
        for k in range(len(recent_entries) - 1, 0, -1):
            smaller_ids = {sid for sid, _, _ in recent_entries[:k]}
            pool = [c for c in non_excluded if c.id not in smaller_ids]
            if pool:
                break

    if not pool:
        pool = non_excluded

    # Choose a series FIRST (weighted equally with standalone stories),
    # then choose the least-played episode inside that series.
    by_series: dict[str, list[CachedStoryItem]] = defaultdict(list)
    for item in pool:
        skey = extract_story_series_key(item.title, channel=item.channel) or item.id
        by_series[skey].append(item)

    chooser = rng if rng is not None else random
    chosen_series_key = chooser.choice(list(by_series.keys()))
    series_items = by_series[chosen_series_key]

    min_play_count = min(s.play_count for s in series_items)
    least_played = [s for s in series_items if s.play_count == min_play_count]
    never_played = [s for s in least_played if not s.last_played_at]
    final_bucket = never_played if never_played else least_played
    return chooser.choice(final_bucket)
