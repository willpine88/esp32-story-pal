"""Extensible skill architecture for Story Backend."""

from .base import Skill, SkillDecision, SkillDependencies, SkillRegistry
from .fairy_tale import FairyTaleSkill

__all__ = [
    "Skill",
    "SkillDecision",
    "SkillDependencies",
    "SkillRegistry",
    "FairyTaleSkill",
]
