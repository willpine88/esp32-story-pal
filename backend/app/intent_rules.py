"""Vietnamese command rules feeding the existing skill safety validator."""

from __future__ import annotations

import difflib
import json
import re
from collections.abc import Sequence

from .models import CachedStoryItem
from .skills.base import SkillDecision
from .skills.fairy_tale import FairyTaleSkill, _violates_guardrail
from .story_catalog import CURATED_FAIRY_TALES
from .story_selector import extract_story_series_key, format_announcement_title
from .youtube import fold_vietnamese

# Prompt's child-speech aliases plus common partial titles.
ALIASES = {
    "tam cam": "Tấm Cám", "thach xanh": "Thạch Sanh", "thach sanh": "Thạch Sanh",
    "khan do": "Cô Bé Quàng Khăn Đỏ", "quang khan do": "Cô Bé Quàng Khăn Đỏ",
    "tre tram dot": "Cây Tre Trăm Đốt", "cay khe": "Ăn Khế Trả Vàng",
    "khe tra vang": "Ăn Khế Trả Vàng", "thuy tinh": "Sơn Tinh Thủy Tinh",
}


def _fold(text: str) -> str:
    return " ".join(re.sub(r"[^a-z0-9 ]", " ", fold_vietnamese(text)).split())


def _has(text: str, phrases: Sequence[str]) -> bool:
    return any(f" {phrase} " in f" {text} " for phrase in phrases)


def _spoken_minutes(text: str) -> int | None:
    units = {"khong": 0, "mot": 1, "hai": 2, "ba": 3, "bon": 4, "tu": 4,
             "nam": 5, "lam": 5, "sau": 6, "bay": 7, "tam": 8, "chin": 9}

    def number(words: list[str]) -> int | None:
        if not words:
            return 0
        if len(words) == 1:
            return 10 if words[0] == "muoi" else units.get(words[0])
        if "tram" in words:
            if len(words) < 2 or words[1] != "tram" or words[0] not in units:
                return None
            rest = words[2:]
            if rest and rest[0] in ("linh", "le"):
                rest = rest[1:]
            tail = number(rest)
            return units[words[0]] * 100 + tail if tail is not None else None
        if words[0] == "muoi" and len(words) == 2:
            tail = units.get(words[1])
            return 10 + tail if tail is not None else None
        if len(words) in (2, 3) and words[0] in units and words[1] == "muoi":
            tail = units.get(words[2]) if len(words) == 3 else 0
            return units[words[0]] * 10 + tail if tail is not None else None
        return None

    match = re.search(r"\bphut\b", text)
    if match:
        words = text[:match.start()].split()
        for start in range(max(0, len(words) - 7), len(words)):
            value = number(words[start:])
            if value is not None:
                return max(1, min(value, 180))
    return None


def _story_query(text: str) -> str:
    # Strip only command edges; title words such as 'Cô Bé' remain intact.
    text = re.sub(r"^(?:(?:be tho|tho|ban|oi|hay|lam on|cho em|cho be|cho con|em muon|be muon|con muon|toi muon)\s+)+", "", text)
    text = re.sub(r"^(?:(?:ke|mo|bat|nghe|doc|mot|cau|chuyen|truyen|co tich)(?:\s+|$))+", "", text)
    text = re.sub(r"(?:\s+(?:di|nha|nhe|nhe a|a|voi|cho be|cho em|cho con|cho be nghe|cho em nghe|cho con nghe|duoc khong))+$", "", " " + text)
    return text.strip()


def _match_title(query: str, stories: Sequence[CachedStoryItem]) -> str | None:
    candidates: list[tuple[str, str]] = [(_fold(k), v) for k, v in ALIASES.items()]
    candidates.extend((_fold(title), title) for title in CURATED_FAIRY_TALES)
    for story in stories:
        title = format_announcement_title(story.title, channel=story.channel)
        candidates.append((extract_story_series_key(story.title, channel=story.channel), title))
        candidates.append((_fold(title), title))
        candidates.extend((_fold(hint), hint.strip()) for hint in story.query_hint.split("|") if hint.strip())
    best_score, best_title = 0.0, None
    for key, title in candidates:
        if not key:
            continue
        if key == query:
            return title
        # Require most of the requested title; never match arbitrary one-word noise.
        score = difflib.SequenceMatcher(None, query, key).ratio()
        if len(query.split()) >= 2 and f" {query} " in f" {key} ":
            score = max(score, 0.94)
        key_words, query_words = key.split(), query.split()
        # Child speech may add misheard words around an otherwise recognizable title.
        # Only use windows for multiword titles; short/common fragments stay conservative.
        if len(key_words) >= 3 and len(query_words) >= len(key_words):
            for start in range(len(query_words) - len(key_words) + 1):
                window = " ".join(query_words[start:start + len(key_words)])
                window_score = difflib.SequenceMatcher(None, window, key).ratio()
                if window_score >= 0.88:
                    score = max(score, window_score)
        if len(query.split()) >= 2 and score >= 0.82 and score > best_score:
            best_score, best_title = score, title
    return best_title


def parse_intent(
    transcript: str,
    *,
    stories: Sequence[CachedStoryItem] = (),
    blocked_keywords: list[str] | None = None,
) -> SkillDecision:
    text = _fold(transcript)
    query = _story_query(text)
    action = "retry"
    story_query = None
    minutes = None
    if _violates_guardrail(transcript, blocked_keywords):
        action = "reject"
    elif _has(text, ("hen gio", "hen tat", "hen ngu", "ngu sau", "tat sau")):
        action = "sleep_timer"
        number = re.search(r"\b(\d+)\s*(?:phut|p)\b", text)
        if number:
            minutes = max(1, min(int(number[1]), 180))
        else:
            minutes = _spoken_minutes(text)
    elif _has(text, ("to len", "lon len", "tang am luong", "tang tieng", "noi to", "nghe to")):
        action = "volume_up"
    elif _has(text, ("nho lai", "nho xuong", "be lai", "giam am luong", "giam tieng", "nho thoi")):
        action = "volume_down"
    elif (_has(text, ("dung",)) and not _has(text, ("dung si",))) or _has(text, ("tam dung", "ngung", "tat di", "tat truyen", "tat chuyen", "thoi ke", "khong nghe nua")):
        action = "pause"
    elif _has(text, ("ke tiep", "nghe tiep", "tiep tuc", "phat tiep", "mo lai")):
        action = "resume"
    elif _has(text, ("chuyen khac", "truyen khac", "chuyen moi", "truyen moi", "doi chuyen", "doi truyen", "ngau nhien")) or (query in ("", "khac", "moi") and _has(text, ("ke chuyen", "ke truyen", "chuyen", "truyen"))):
        action = "next"
    elif query:
        matched = _match_title(query, stories)
        if matched or _has(text, ("chuyen", "truyen", "co tich")):
            action = "play_story"
            # An unknown explicit story keeps the original transcript as YouTube query.
            story_query = matched or transcript
    return FairyTaleSkill().parse_and_validate(json.dumps({
        "safe": action != "reject", "transcript": transcript, "action": action,
        "story_query": story_query, "sleep_minutes": minutes,
    }, ensure_ascii=False), {"blocked_keywords": blocked_keywords or []})
