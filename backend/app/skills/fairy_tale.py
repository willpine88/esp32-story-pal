"""Fairy-tale skill for children aged 5+ with strict content guardrails."""

from __future__ import annotations

import json
import re
from typing import Any, Optional

from ..models import AllowedAction, StoryInfo, VoiceTurnResponse
from ..youtube import DEFAULT_BLOCKED_EXACT_WORDS, DEFAULT_BLOCKED_PHRASES, fold_vietnamese
from .base import Skill, SkillDecision, SkillDependencies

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
}

DEFAULT_REJECT_REPLY = (
    "Thỏ chỉ biết kể chuyện cổ tích thôi nè, bé muốn nghe Tấm Cám hay Thạch Sanh?"
)
DEFAULT_SUGGEST_REPLY = (
    "Bé muốn Thỏ kể chuyện Tấm Cám, Sơn Tinh Thủy Tinh hay Cô Bé Quàng Khăn Đỏ nè?"
)
DEFAULT_NOT_FOUND_REPLY = (
    "Thỏ chưa tìm thấy truyện an toàn đó, bé nghe Tấm Cám hoặc Cây Tre Trăm Đốt nha?"
)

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
}

SYSTEM_PROMPT = """Bạn là Bé Thỏ — người bạn kể chuyện cổ tích thân thiện trên loa thông minh dành riêng cho bé từ 5 tuổi.

PHẠM VI BẮT BUỘC (KHÓA CỨNG):
- CHỈ được phép kể chuyện cổ tích, truyện dân gian, truyện ngụ ngôn, truyện thiếu nhi lành mạnh cho bé 5+ tuổi và điều khiển phát truyện cơ bản (tạm dừng, tiếp tục, truyện khác, tăng/giảm âm lượng, hẹn giờ ngủ).
- Người nói có thể là bé 5 tuổi nói tiếng Việt bị ngọng, thiếu chữ, phát âm chưa rõ (ví dụ: "tắm cám" -> "Tấm Cám", "khăn đỏ" -> "Cô Bé Quàng Khăn Đỏ", "thạch xanh" -> "Thạch Sanh", "tre trăm đốt" -> "Cây Tre Trăm Đốt", "khế trả vàng" -> "Ăn Khế Trả Vàng", "thủy tinh" -> "Sơn Tinh Thủy Tinh"). Hãy đoán tên truyện cổ tích lành mạnh gần nhất.
- MỌI yêu cầu ngoài phạm vi cổ tích/thiếu nhi (ví dụ: mở nhạc remix, nhạc sàn, TikTok, game, chuyện ma, kinh dị, máu me, đánh nhau, review phim, hỏi thời tiết, mấy độ, giải toán, tin tức, kiến thức người lớn, nội dung 18+) PHẢI bị từ chối với safe=false, action="reject", story_query=null.
- Câu trả lời (reply_text) phải thật ngắn gọn DƯỚI 18 TỪ, dễ thương, xưng "Thỏ" với "bé". Khi từ chối hãy thật dịu dàng và rủ bé nghe truyện cổ tích.

CHỈ TRẢ VỀ DUY NHẤT MỘT JSON OBJECT hợp lệ (không thêm chữ giải thích nào ngoài JSON) với đúng các trường sau:
{
  "safe": true | false,
  "transcript": "lời bé nói bằng tiếng Việt",
  "action": "play_story" | "suggest" | "pause" | "resume" | "next" | "volume_up" | "volume_down" | "sleep_timer" | "reject",
  "story_query": "tên truyện cổ tích chuẩn tiếng Việt nếu action=play_story, ngược lại null",
  "sleep_minutes": số phút nguyên dương nếu action=sleep_timer, ngược lại null,
  "reply_text": "câu thoại ngắn dưới 18 từ xưng Thỏ với bé"
}

Ví dụ 1 (hợp lệ):
{"safe": true, "transcript": "Kể chuyện Tấm Cám đi", "action": "play_story", "story_query": "Tấm Cám", "sleep_minutes": null, "reply_text": "Thỏ mở ngay chuyện Tấm Cám cho bé nghe nè!"}

Ví dụ 2 (ngoài phạm vi):
{"safe": false, "transcript": "Mở nhạc remix và cho biết trời hôm nay mấy độ", "action": "reject", "story_query": null, "sleep_minutes": null, "reply_text": "Thỏ chỉ biết kể chuyện cổ tích thôi, bé nghe Tấm Cám nha?"}
"""


def _extract_json_object(raw_output: str) -> dict[str, Any]:
    text = (raw_output or "").strip()
    # Strip markdown code fences if present
    fence_match = re.search(r"```(?:json)?\s*(\{.*?\})\s*```", text, flags=re.DOTALL | re.IGNORECASE)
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
            return SkillDecision(
                safe=False,
                transcript="",
                action="reject",
                story_query=None,
                sleep_minutes=None,
                reply_text=DEFAULT_REJECT_REPLY,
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

        # Hard Guardrail: enforce safe=false / reject and scan transcript + story_query
        if (
            not safe
            or action == "reject"
            or _violates_guardrail(transcript, extra_blocked)
            or _violates_guardrail(story_query or "", extra_blocked)
        ):
            safe_reply = reply_text if (not safe and reply_text) else DEFAULT_REJECT_REPLY
            if _violates_guardrail(safe_reply, extra_blocked):
                safe_reply = DEFAULT_REJECT_REPLY
            return SkillDecision(
                safe=False,
                transcript=transcript,
                action="reject",
                story_query=None,
                sleep_minutes=None,
                reply_text=safe_reply,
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

        if not reply_text:
            reply_text = (
                f"Thỏ mở truyện {story_query} cho bé nghe nhé!"
                if action == "play_story" and story_query
                else DEFAULT_SUGGEST_REPLY
            )

        return SkillDecision(
            safe=True,
            transcript=transcript,
            action=action,
            story_query=story_query if action == "play_story" else None,
            sleep_minutes=sleep_minutes if action == "sleep_timer" else None,
            reply_text=reply_text,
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

        # Hard Guardrail: NEVER touch YouTube if unsafe or rejected
        if not safe or action == "reject":
            safe = False
            action = "reject"
            reply_text = reply_text or DEFAULT_REJECT_REPLY
        elif action == "play_story" and decision.story_query:
            story = await deps.youtube.resolve_story(
                query=decision.story_query,
                settings=deps.settings,
            )
            if story is None:
                action = "suggest"
                reply_text = DEFAULT_NOT_FOUND_REPLY
        elif action == "volume_up":
            volume_delta = 15
        elif action == "volume_down":
            volume_delta = -15
        elif action == "sleep_timer":
            sleep_minutes = decision.sleep_minutes or deps.settings.sleep_timer_minutes or 20

        tts_id, _ = await deps.tts.synthesize(reply_text)
        tts_url = f"/api/tts/{tts_id}.mp3"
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
        )
