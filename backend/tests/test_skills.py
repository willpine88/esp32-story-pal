"""Tests for extensible Skill interface and FairyTaleSkill guardrails."""

from __future__ import annotations

import asyncio
from pathlib import Path
from typing import Any

from app.models import ParentSettings, StoryInfo, VoiceTurnResponse
from app.skills import FairyTaleSkill, Skill, SkillDecision, SkillDependencies, SkillRegistry
from app.storage import Storage


class DummyTutorSkill(Skill):
    id = "english_tutor"
    name = "English Tutor v2"
    description = "Future v2 plugin test skill"

    def build_system_prompt(self, context: dict[str, Any] | None = None) -> str:
        return "Teach simple English words."

    def parse_and_validate(
        self, raw_output: str, context: dict[str, Any] | None = None
    ) -> SkillDecision:
        return SkillDecision(safe=True, transcript="apple", action="suggest", reply_text="Apple!")

    async def execute(
        self, decision: SkillDecision, deps: SkillDependencies
    ) -> VoiceTurnResponse:
        return VoiceTurnResponse(
            safe=True,
            mood="happy",
            transcript=decision.transcript,
            action="suggest",
            reply_text=decision.reply_text,
            tts_url="/api/tts/dummy.mp3",
        )


class FakeYouTube:
    def __init__(self) -> None:
        self.calls: list[str] = []

    async def resolve_story(self, *, query: str, settings: ParentSettings) -> StoryInfo:
        self.calls.append(query)
        return StoryInfo(
            id="yt_tamcam01",
            title="Truyện Cổ Tích Tấm Cám",
            channel="Kể Chuyện Cổ Tích",
            duration_sec=420,
            audio_url="/api/audio/yt_tamcam01.mp3",
            cached=False,
            size_bytes=123456,
        )


class FakeTTS:
    def __init__(self, tmp_path: Path) -> None:
        self.tmp_path = tmp_path
        self.texts: list[str] = []

    async def synthesize(self, text: str) -> tuple[str, Path]:
        self.texts.append(text)
        p = self.tmp_path / "reply.mp3"
        p.write_bytes(b"ID3fake")
        return "fake1234", p


def test_skill_registry_supports_v2_plugin() -> None:
    registry = SkillRegistry(default_skill_id="fairy_tale")
    registry.register(FairyTaleSkill())
    registry.register(DummyTutorSkill())

    assert registry.get("fairy_tale").id == "fairy_tale"
    assert registry.get("english_tutor").id == "english_tutor"
    # Unknown skill falls back safely to default fairy_tale
    assert registry.get("nonexistent_skill").id == "fairy_tale"
    ids = {s["id"] for s in registry.list_skills()}
    assert ids == {"fairy_tale", "english_tutor"}


def test_fairy_tale_parses_fenced_json_play_story() -> None:
    skill = FairyTaleSkill()
    raw = """```json
    {
      "safe": true,
      "transcript": "Kể chuyện Tấm Cám đi",
      "action": "play_story",
      "story_query": "Tấm Cám",
      "sleep_minutes": null,
      "reply_text": "Thỏ mở ngay chuyện Tấm Cám cho bé nghe nè!"
    }
    ```"""
    decision = skill.parse_and_validate(raw)
    assert decision.safe is True
    assert decision.action == "play_story"
    assert decision.story_query == "Tấm Cám"
    assert "Tấm Cám" in decision.reply_text


def test_fairy_tale_hard_guardrail_blocks_out_of_scope_even_if_model_says_safe() -> None:
    skill = FairyTaleSkill()
    raw = (
        '{"safe": true, "transcript": "Mở nhạc remix và cho biết trời hôm nay mấy độ", '
        '"action": "play_story", "story_query": "nhạc remix sôi động", '
        '"sleep_minutes": null, "reply_text": "Thỏ mở nhạc remix nhé!"}'
    )
    decision = skill.parse_and_validate(raw)
    assert decision.safe is False
    assert decision.action == "reject"
    assert decision.story_query is None
    assert "remix" not in decision.reply_text.lower()


def test_fairy_tale_reject_never_calls_youtube(tmp_path: Path) -> None:
    skill = FairyTaleSkill()
    storage = Storage(tmp_path / "test.db")
    fake_yt = FakeYouTube()
    fake_tts = FakeTTS(tmp_path)
    deps = SkillDependencies(
        storage=storage,
        youtube=fake_yt,  # type: ignore[arg-type]
        tts=fake_tts,  # type: ignore[arg-type]
        settings=ParentSettings(),
    )

    decision = SkillDecision(
        safe=False,
        transcript="Mở chuyện ma kinh dị",
        action="reject",
        story_query="chuyện ma",
        reply_text="Thỏ chỉ kể chuyện cổ tích vui thôi, bé nghe Tấm Cám nha?",
    )
    res = asyncio.run(skill.execute(decision, deps))

    assert res.safe is False
    assert res.action == "reject"
    assert res.story is None
    assert fake_yt.calls == []
    assert res.tts_url == "/api/tts/fake1234.mp3"
    storage.close()


def test_fairy_tale_play_story_resolves_and_generates_tts(tmp_path: Path) -> None:
    skill = FairyTaleSkill()
    storage = Storage(tmp_path / "test.db")
    fake_yt = FakeYouTube()
    fake_tts = FakeTTS(tmp_path)
    deps = SkillDependencies(
        storage=storage,
        youtube=fake_yt,  # type: ignore[arg-type]
        tts=fake_tts,  # type: ignore[arg-type]
        settings=ParentSettings(),
    )

    decision = SkillDecision(
        safe=True,
        transcript="Kể chuyện Tấm Cám đi",
        action="play_story",
        story_query="Tấm Cám",
        reply_text="Thỏ mở chuyện Tấm Cám cho bé nghe nè!",
    )
    res = asyncio.run(skill.execute(decision, deps))

    assert res.safe is True
    assert res.action == "play_story"
    assert res.story is not None
    assert res.story.id == "yt_tamcam01"
    assert fake_yt.calls == ["Tấm Cám"]
    storage.close()
