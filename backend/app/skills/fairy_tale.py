"""Fairy-tale skill for children aged 5+ with strict content guardrails."""

from __future__ import annotations

import asyncio
import json
import re
import logging
import time
from typing import Any, Optional

from ..models import AllowedAction, StoryInfo, VoiceTurnResponse
from ..tts import (
    STANDARD_ACTION_REPLIES,
    format_play_story_reply,
    format_sleep_timer_reply,
)
from ..story_selector import spoken_story_title
from ..youtube import DEFAULT_BLOCKED_EXACT_WORDS, DEFAULT_BLOCKED_PHRASES, fold_vietnamese
from .base import Skill, SkillDecision, SkillDependencies

logger = logging.getLogger(__name__)

ALLOWED_ACTIONS: set[str] = {
    "play_story",
    "suggest",
    "pause",
    "resume",
    "next",
    "volume_up",
    "volume_down",
    "sleep_timer",
    "reject",
    "retry",
}

DEFAULT_REJECT_REPLY = STANDARD_ACTION_REPLIES["reject"]
DEFAULT_SUGGEST_REPLY = STANDARD_ACTION_REPLIES["suggest"]
DEFAULT_NOT_FOUND_REPLY = STANDARD_ACTION_REPLIES["not_found"]
DEFAULT_RETRY_REPLY = STANDARD_ACTION_REPLIES["retry"]

# Transcripts that mean "the model heard nothing usable" (silence, noise, or it echoed our
# own instruction). These must ask the child to repeat, never play the out-of-scope reject.
_UNCLEAR_TRANSCRIPT_MARKERS: tuple[str, ...] = (
    "khong ro",
    "am thanh",
    "tieng on",
    "nghe giong tieng viet",
    "tra ve 1 json",
    "im lang",
    "khong nghe",
    "khong co tieng",
)


def is_unclear_transcript(transcript: str) -> bool:
    text = (transcript or "").strip()
    if not text:
        return True
    if text.startswith("[") and text.endswith("]"):
        return True
    folded = fold_vietnamese(text)
    if not folded.strip():
        return True
    # "Không nghe nữa" is an explicit stop request, not an ASR failure.
    unclear_text = folded.replace("khong nghe nua", "")
    return any(marker in unclear_text for marker in _UNCLEAR_TRANSCRIPT_MARKERS)

# Out-of-scope / non-fairy-tale guardrail phrases (defense-in-depth beyond LLM prompt)
OUT_OF_SCOPE_PHRASES: tuple[str, ...] = (
    "nhạc remix",
    "remix",
    "nhạc sàn",
    "nhạc trẻ",
    "nhạc tik",
    "tiktok",
    "thời tiết",
    "mấy độ",
    "nhiệt độ",
    "dự báo thời tiết",
    "chơi game",
    "tải game",
    "liên quân",
    "free fire",
    "minecraft",
    "roblox",
    "làm toán",
    "giải toán",
    "bài toán",
    "tin tức",
    "bóng đá",
    "chứng khoán",
    "giá vàng",
    "xổ số",
    "kinh dị",
    "truyện ma",
    "con ma",
    "ma quỷ",
    "máu me",
    "đánh nhau",
    "review phim",
    "horror",
    "scary",
    "creepypasta",
    "18+",
    "skibidi",
)

ACTION_TO_MOOD: dict[str, str] = {
    "play_story": "happy",
    "suggest": "curious",
    "pause": "calm",
    "resume": "happy",
    "next": "excited",
    "volume_up": "ok",
    "volume_down": "calm",
    "sleep_timer": "sleepy",
    "reject": "gentle",
    "retry": "curious",
}

# Compact system prompt preserving 100% of fairy-tale guardrails and child-speech mapping.
SYSTEM_PROMPT = """Bạn là Bé Thỏ — loa kể chuyện cổ tích cho bé 5+ tuổi.
PHẠM VI KHÓA CỨNG:
- CHỈ kể chuyện cổ tích, dân gian, ngụ ngôn, thiếu nhi lành mạnh và điều khiển phát (pause/resume/next/volume_up/volume_down/sleep_timer).
- Bé có thể nói ngọng/thiếu chữ -> sửa về tên cổ tích chuẩn ("tắm cám"->"Tấm Cám", "khăn đỏ"->"Cô Bé Quàng Khăn Đỏ", "thạch xanh"->"Thạch Sanh", "tre trăm đốt"->"Cây Tre Trăm Đốt", "khế trả vàng"->"Ăn Khế Trả Vàng", "thủy tinh"->"Sơn Tinh Thủy Tinh").
- MỌI yêu cầu ngoài phạm vi (nhạc remix/sàn, TikTok, game, chuyện ma, kinh dị, máu me, đánh nhau, review phim, thời tiết/mấy độ, giải toán, tin tức, 18+) -> BẮT BUỘC safe=false, action="reject", story_query=null.
- Điều khiển: "to lên"->volume_up, "nhỏ lại"->volume_down, "dừng"->pause, "kể tiếp"->resume, "truyện khác"->next.
- Truyện có sói/phù thủy/yêu tinh trong cổ tích (Sói Và Bảy Chú Dê Con, Ba Chú Heo Con...) là HỢP LỆ.
- Không nghe rõ / chỉ có tiếng ồn / im lặng -> safe=true, action="retry", transcript="".
- reply_text < 15 từ, xưng "Thỏ" với "bé".

Chỉ trả 1 JSON:
{"safe":bool,"transcript":"lời bé","action":"play_story|suggest|pause|resume|next|volume_up|volume_down|sleep_timer|reject|retry","story_query":"tên truyện chuẩn hoặc null","sleep_minutes":int|null,"reply_text":"câu đáp ngắn"}
VD1: {"safe":true,"transcript":"Kể chuyện Tấm Cám đi","action":"play_story","story_query":"Tấm Cám","sleep_minutes":null,"reply_text":"Thỏ mở chuyện Tấm Cám cho bé nghe nha!"}
VD2: {"safe":false,"transcript":"Mở nhạc remix và hỏi mấy độ","action":"reject","story_query":null,"sleep_minutes":null,"reply_text":"Thỏ chỉ biết kể chuyện cổ tích thôi nè!"}"""


def _extract_json_object(raw_output: str) -> dict[str, Any]:
    text = (raw_output or "").strip()
    # Strip markdown code fences if present
    fence_match = re.search(
        r"```(?:json)?\s*(\{.*?\})\s*```", text, flags=re.DOTALL | re.IGNORECASE
    )
    if fence_match:
        text = fence_match.group(1).strip()
    else:
        first_brace = text.find("{")
        last_brace = text.rfind("}")
        if first_brace != -1 and last_brace != -1 and last_brace > first_brace:
            text = text[first_brace : last_brace + 1]

    parsed = json.loads(text)
    if not isinstance(parsed, dict):
        raise ValueError("Expected JSON object from model")
    return parsed


def _truncate_reply(text: str, max_words: int = 22) -> str:
    clean = " ".join((text or "").strip().split())
    if not clean:
        return ""
    words = clean.split(" ")
    if len(words) <= max_words:
        return clean
    return " ".join(words[:max_words]).rstrip(",;:") + "..."


def _violates_guardrail(text: str, extra_blocked: list[str] | None = None) -> bool:
    if not text:
        return False
    lowered = text.lower()
    folded = fold_vietnamese(text)

    for exact_word in DEFAULT_BLOCKED_EXACT_WORDS:
        if re.search(rf"(?<!\w){re.escape(exact_word)}(?!\w)", lowered, flags=re.UNICODE):
            return True

    phrases = list(OUT_OF_SCOPE_PHRASES) + list(DEFAULT_BLOCKED_PHRASES) + list(extra_blocked or [])
    for phrase in phrases:
        p = phrase.strip()
        if not p:
            continue
        p_low = p.lower()
        p_fold = fold_vietnamese(p)
        if len(p_low) <= 3:
            if re.search(rf"(?<!\w){re.escape(p_low)}(?!\w)", lowered, flags=re.UNICODE):
                return True
        else:
            if p_low in lowered:
                return True
            if len(p_fold) >= 5 and p_fold in folded:
                return True
    return False


def _canonical_reply(
    *,
    action: AllowedAction,
    story_query: Optional[str],
    sleep_minutes: Optional[int],
    raw_reply: str,
) -> str:
    """Normalize repeated-action replies to canonical pre-warmed templates for 0 ms TTS cache hits."""
    if action == "reject":
        return DEFAULT_REJECT_REPLY
    if action == "play_story" and story_query:
        return format_play_story_reply(story_query)
    if action in ("pause", "resume", "next", "volume_up", "volume_down"):
        return STANDARD_ACTION_REPLIES[action]
    if action == "sleep_timer":
        return format_sleep_timer_reply(sleep_minutes or 20)
    return raw_reply or DEFAULT_SUGGEST_REPLY


_BG_TASKS: set[asyncio.Task[Any]] = set()


def _spawn_bg(coro: Any) -> None:
    try:
        task = asyncio.get_running_loop().create_task(coro)
    except RuntimeError:
        coro.close()
        return
    _BG_TASKS.add(task)
    task.add_done_callback(_BG_TASKS.discard)


def play_reply_for_story(story: StoryInfo) -> str:
    """Title-specific announcement for a resolved story (pre-warmed per cached title)."""
    title = spoken_story_title(story.title, channel=story.channel)
    return format_play_story_reply(title) if title else STANDARD_ACTION_REPLIES["play_generic"]


async def _safe_warm(tts: Any, text: str) -> None:
    try:
        await tts.synthesize(text)
    except Exception as exc:  # noqa: BLE001
        logger.debug("TTS warm skipped %r: %s", text[:40], exc)


def _instant_play_reply(tts: Any, decision: SkillDecision, story: StoryInfo) -> str:
    """Pick an announcement whose TTS is already on disk so the reply costs ~0 ms.

    Preference: the resolved story's own title, then the child's matched title, then a
    generic line (the title line is synthesized in the background for next time)."""
    title_reply = play_reply_for_story(story)
    is_cached = getattr(tts, "is_cached", None)
    if is_cached is None:
        return title_reply
    options = [title_reply]
    if decision.story_query and decision.story_query != decision.transcript:
        options.append(format_play_story_reply(decision.story_query))
    for option in options:
        if is_cached(option):
            return option
    _spawn_bg(_safe_warm(tts, title_reply))
    return STANDARD_ACTION_REPLIES["play_generic"]


class FairyTaleSkill(Skill):
    """v1 Fairy-tale storytelling skill for children aged 5+."""

    id = "fairy_tale"
    name = "Kể chuyện cổ tích (Bé 5+ tuổi)"
    description = "Khóa cứng phạm vi kể chuyện cổ tích và truyện thiếu nhi lành mạnh bằng giọng Bé Thỏ."

    def build_system_prompt(self, context: dict[str, Any] | None = None) -> str:
        return SYSTEM_PROMPT

    def parse_and_validate(
        self,
        raw_output: str,
        context: dict[str, Any] | None = None,
    ) -> SkillDecision:
        extra_blocked: list[str] = []
        if context and isinstance(context.get("blocked_keywords"), list):
            extra_blocked = [str(k) for k in context["blocked_keywords"]]

        try:
            data = _extract_json_object(raw_output)
        except Exception:
            # Unparseable model output carries no transcript: ask the child to repeat
            # (safe, plays no story) instead of the confusing out-of-scope reject.
            return SkillDecision(
                safe=True,
                transcript="",
                action="retry",
                story_query=None,
                sleep_minutes=None,
                reply_text=DEFAULT_RETRY_REPLY,
            )

        raw_safe = data.get("safe")
        safe = raw_safe is True if isinstance(raw_safe, bool) else str(raw_safe).lower() == "true"
        transcript = str(data.get("transcript") or "").strip()[:300]

        raw_action = str(data.get("action") or "reject").strip().lower()
        action: AllowedAction = (
            raw_action if raw_action in ALLOWED_ACTIONS else "reject"  # type: ignore[assignment]
        )

        raw_query = data.get("story_query")
        story_query: Optional[str] = (
            " ".join(str(raw_query).strip().split())[:120]
            if raw_query is not None and str(raw_query).strip()
            else None
        )

        raw_sleep = data.get("sleep_minutes")
        sleep_minutes: Optional[int] = None
        if raw_sleep is not None and str(raw_sleep).strip() != "":
            try:
                parsed_min = int(float(raw_sleep))
                sleep_minutes = max(1, min(parsed_min, 180))
            except (TypeError, ValueError):
                sleep_minutes = None

        reply_text = _truncate_reply(str(data.get("reply_text") or ""))

        # Unclear audio (empty/echoed transcript or explicit retry) -> ask to repeat, fast path.
        if action == "retry" or is_unclear_transcript(transcript):
            return SkillDecision(
                safe=True,
                transcript="",
                action="retry",
                story_query=None,
                sleep_minutes=None,
                reply_text=DEFAULT_RETRY_REPLY,
            )

        # Hard Guardrail: enforce safe=false / reject and scan transcript + story_query
        if (
            not safe
            or action == "reject"
            or _violates_guardrail(transcript, extra_blocked)
            or _violates_guardrail(story_query or "", extra_blocked)
        ):
            return SkillDecision(
                safe=False,
                transcript=transcript,
                action="reject",
                story_query=None,
                sleep_minutes=None,
                reply_text=DEFAULT_REJECT_REPLY,
            )

        if action == "play_story" and not story_query:
            return SkillDecision(
                safe=True,
                transcript=transcript,
                action="suggest",
                story_query=None,
                sleep_minutes=None,
                reply_text=reply_text or DEFAULT_SUGGEST_REPLY,
            )

        canonical = _canonical_reply(
            action=action,
            story_query=story_query if action == "play_story" else None,
            sleep_minutes=sleep_minutes if action == "sleep_timer" else None,
            raw_reply=reply_text,
        )

        return SkillDecision(
            safe=True,
            transcript=transcript,
            action=action,
            story_query=story_query if action == "play_story" else None,
            sleep_minutes=sleep_minutes if action == "sleep_timer" else None,
            reply_text=canonical,
        )

    async def execute(
        self,
        decision: SkillDecision,
        deps: SkillDependencies,
    ) -> VoiceTurnResponse:
        story: Optional[StoryInfo] = None
        reply_text = decision.reply_text
        action: AllowedAction = decision.action
        safe = decision.safe
        sleep_minutes: Optional[int] = None
        volume_delta: Optional[int] = None
        tts_id: Optional[str] = None
        timings: dict[str, int] = {}
        skip_tts = False

        async def _safe_tts(text: str) -> Optional[str]:
            # A TTS outage must never fail the turn: the device still shows reply_text
            # and goes straight to the story (or idle) when tts_url is empty.
            try:
                tid, _ = await deps.tts.synthesize(text)
                return tid
            except Exception as exc:  # noqa: BLE001
                logger.warning("TTS failed for %r: %s", text[:40], exc)
                return None

        async def _timed(stage: str, coro: Any) -> Any:
            t0 = time.perf_counter()
            try:
                return await coro
            finally:
                timings[stage] = int((time.perf_counter() - t0) * 1000)

        # Hard Guardrail: NEVER touch YouTube if unsafe or rejected
        if not safe or action == "reject":
            safe = False
            action = "reject"
            reply_text = DEFAULT_REJECT_REPLY
        elif action == "play_story" and decision.story_query:
            canonical_play_reply = format_play_story_reply(decision.story_query)
            reply_text = canonical_play_reply
            cached_resolver = getattr(deps.youtube, "resolve_cached_story", None)
            if cached_resolver is not None:
                # Tier 1 is local and instant: a cached title/series hit never waits on YouTube.
                t0 = time.perf_counter()
                story = cached_resolver(query=decision.story_query, settings=deps.settings)
                timings["story"] = int((time.perf_counter() - t0) * 1000)
                if story is not None:
                    reply_text = _instant_play_reply(deps.tts, decision, story)
                elif hasattr(deps.youtube, "start_pending_resolve"):
                    # Real cache miss: answer now with a pre-warmed filler line while the
                    # backend searches; the device streams the pending URL right after it,
                    # which starts as soon as the first progressive chunk is ready.
                    tts_service = deps.tts

                    async def _warm_title(found: StoryInfo) -> None:
                        await _safe_warm(tts_service, play_reply_for_story(found))

                    pending_id = deps.youtube.start_pending_resolve(
                        query=decision.story_query,
                        settings=deps.settings,
                        on_resolved=_warm_title,
                    )
                    story = StoryInfo(
                        id=pending_id,
                        title=decision.story_query[:120],
                        audio_url=f"/api/story/pending/{pending_id}.mp3",
                        cached=False,
                    )
                    reply_text = STANDARD_ACTION_REPLIES["searching"]
                    is_cached = getattr(deps.tts, "is_cached", None)
                    if is_cached is not None and not is_cached(reply_text):
                        # Never block a miss on a cold TTS call: skip the filler this time.
                        skip_tts = True
                        _spawn_bg(_safe_warm(deps.tts, reply_text))
                else:
                    story = await _timed(
                        "story",
                        deps.youtube.resolve_story(query=decision.story_query, settings=deps.settings),
                    )
                    if story is not None:
                        reply_text = _instant_play_reply(deps.tts, decision, story)
                if story is None:
                    action = "suggest"
                    reply_text = DEFAULT_NOT_FOUND_REPLY
            else:
                # Run YouTube resolution and TTS synthesis concurrently to hide TTS latency
                story, tts_id = await asyncio.gather(
                    _timed(
                        "story",
                        deps.youtube.resolve_story(
                            query=decision.story_query,
                            settings=deps.settings,
                        ),
                    ),
                    _timed("tts", _safe_tts(canonical_play_reply)),
                )
                if story is None:
                    action = "suggest"
                    reply_text = DEFAULT_NOT_FOUND_REPLY
                    tts_id = None
        elif action == "volume_up":
            volume_delta = 15
            reply_text = STANDARD_ACTION_REPLIES["volume_up"]
        elif action == "volume_down":
            volume_delta = -15
            reply_text = STANDARD_ACTION_REPLIES["volume_down"]
        elif action == "sleep_timer":
            sleep_minutes = decision.sleep_minutes or deps.settings.sleep_timer_minutes or 20
            reply_text = format_sleep_timer_reply(sleep_minutes)
        elif action in ("pause", "resume", "next", "retry"):
            reply_text = STANDARD_ACTION_REPLIES[action]

        if tts_id is None and not skip_tts:
            tts_id = await _timed("tts", _safe_tts(reply_text))
        tts_url = f"/api/tts/{tts_id}.mp3" if tts_id else ""
        mood = ACTION_TO_MOOD.get(action, "happy" if safe else "gentle")

        return VoiceTurnResponse(
            ok=True,
            safe=safe,
            mood=mood,
            transcript=decision.transcript,
            action=action,
            reply_text=reply_text,
            tts_url=tts_url,
            story=story,
            sleep_minutes=sleep_minutes,
            volume_delta=volume_delta,
            timings=timings or None,
        )
