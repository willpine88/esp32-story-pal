"""Abstract Skill interface and registry so future skills (e.g. english_tutor) plug in cleanly."""

from __future__ import annotations

from abc import ABC, abstractmethod
from dataclasses import dataclass
from typing import Any, Optional

from ..models import AllowedAction, ParentSettings, VoiceTurnResponse
from ..storage import Storage
from ..tts import TTSService
from ..youtube import YouTubeSafeResolver


@dataclass
class SkillDecision:
    safe: bool
    transcript: str
    action: AllowedAction
    story_query: Optional[str] = None
    sleep_minutes: Optional[int] = None
    reply_text: str = ""


@dataclass
class SkillDependencies:
    storage: Storage
    youtube: YouTubeSafeResolver
    tts: TTSService
    settings: ParentSettings


class Skill(ABC):
    """Base contract for all voice skills."""

    id: str = ""
    name: str = ""
    description: str = ""

    @abstractmethod
    def build_system_prompt(self, context: dict[str, Any] | None = None) -> str:
        """Build the system prompt sent alongside the child's audio turn."""

    @abstractmethod
    def parse_and_validate(
        self,
        raw_output: str,
        context: dict[str, Any] | None = None,
    ) -> SkillDecision:
        """Parse structured JSON from the LLM and apply hard safety guardrails."""

    @abstractmethod
    async def execute(
        self,
        decision: SkillDecision,
        deps: SkillDependencies,
    ) -> VoiceTurnResponse:
        """Execute the validated decision (resolve story, generate TTS, return response)."""


class SkillRegistry:
    """Registry holding enabled skills; defaults safely to fairy_tale."""

    def __init__(self, default_skill_id: str = "fairy_tale") -> None:
        self._skills: dict[str, Skill] = {}
        self.default_skill_id = default_skill_id

    def register(self, skill: Skill) -> None:
        if not skill.id:
            raise ValueError("Skill must define a non-empty id")
        self._skills[skill.id] = skill

    def get(self, skill_id: str) -> Skill:
        if skill_id in self._skills:
            return self._skills[skill_id]
        if self.default_skill_id in self._skills:
            return self._skills[self.default_skill_id]
        raise KeyError(f"Skill not found: {skill_id}")

    def list_skills(self) -> list[dict[str, str]]:
        return [
            {
                "id": s.id,
                "name": s.name,
                "description": s.description,
            }
            for s in self._skills.values()
        ]
