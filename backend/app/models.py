"""Pydantic data models for API requests and responses."""

from __future__ import annotations

from typing import Literal, Optional

from pydantic import BaseModel, Field

AllowedAction = Literal[
    "play_story",
    "suggest",
    "pause",
    "resume",
    "next",
    "volume_up",
    "volume_down",
    "sleep_timer",
    "reject",
]


class StoryInfo(BaseModel):
    id: str
    title: str
    channel: str = ""
    duration_sec: int = 0
    audio_url: str
    cached: bool = False
    size_bytes: int = 0


class VoiceTurnResponse(BaseModel):
    ok: bool = True
    safe: bool
    mood: str
    transcript: str
    action: AllowedAction
    reply_text: str
    tts_url: str
    story: Optional[StoryInfo] = None
    sleep_minutes: Optional[int] = None
    volume_delta: Optional[int] = None
    latency_ms: Optional[int] = None


class ParentSettings(BaseModel):
    max_volume: int = Field(default=95, ge=10, le=100)
    sleep_timer_minutes: int = Field(default=20, ge=0, le=180)
    vad_silence_ms: int = Field(default=1200, ge=300, le=5000)
    vad_threshold: float = Field(default=0.025, ge=0.001, le=1.0)
    strict_allowlist_only: bool = False
    allowed_channels: list[str] = Field(
        default_factory=lambda: [
            "Quà Tặng Cuộc Sống",
            "Kể Chuyện Cổ Tích",
            "Cổ Tích Việt Nam",
            "Truyện Cổ Tích",
            "POPS Kids",
            "Vườn Cổ Tích",
            "Kênh Thiếu Nhi - BHMEDIA",
            "Chuyện Kể Cho Bé",
            "Bé Nghe Kể Chuyện",
            "Kho Tàng Truyện Cổ Tích",
        ]
    )
    blocked_keywords: list[str] = Field(
        default_factory=lambda: [
            "kinh dị",
            "ma quỷ",
            "máu me",
            "đánh nhau",
            "review phim",
            "remix",
            "18+",
            "horror",
            "scary",
            "creepypasta",
            "bạo lực",
            "tiktok",
            "nhạc sàn",
            "skibidi",
        ]
    )
    active_skill: str = "fairy_tale"


class ParentSettingsUpdate(BaseModel):
    max_volume: Optional[int] = Field(default=None, ge=10, le=100)
    sleep_timer_minutes: Optional[int] = Field(default=None, ge=0, le=180)
    vad_silence_ms: Optional[int] = Field(default=None, ge=300, le=5000)
    vad_threshold: Optional[float] = Field(default=None, ge=0.001, le=1.0)
    strict_allowlist_only: Optional[bool] = None
    allowed_channels: Optional[list[str]] = None
    blocked_keywords: Optional[list[str]] = None
    active_skill: Optional[str] = None


class CachedStoryItem(BaseModel):
    id: str
    youtube_id: str = ""
    title: str
    channel: str = ""
    duration_sec: int = 0
    query_hint: str = ""
    size_bytes: int = 0
    audio_url: str
    created_at: str
    last_played_at: Optional[str] = None
    play_count: int = 0


class HistoryEntry(BaseModel):
    id: int
    created_at: str
    transcript: str
    action: str
    safe: bool
    reply_text: str
    story_id: Optional[str] = None
    story_title: Optional[str] = None
    skill_id: str
    latency_ms: int = 0


class OtaMetadata(BaseModel):
    available: bool
    version: str = ""
    notes: str = ""
    sha256: str = ""
    size: int = 0
    uploaded_at: str = ""
    download_url: str = ""


class DeviceConfigResponse(BaseModel):
    max_volume: int
    sleep_timer_minutes: int
    vad_silence_ms: int
    vad_threshold: float
    active_skill: str
    ota_version: str = ""


class HealthResponse(BaseModel):
    status: str = "ok"
    version: str
    model: str
    active_skill: str
    cached_stories: int
    ota_version: str = ""


class NextStoryRequest(BaseModel):
    exclude_id: Optional[str] = None


class NextStoryResponse(BaseModel):
    ok: bool = True
    reply_text: str
    tts_url: str
    story: StoryInfo
