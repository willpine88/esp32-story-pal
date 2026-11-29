"""Pydantic data models for API requests and responses."""

from __future__ import annotations

import re
from typing import Literal, Optional

from pydantic import BaseModel, Field, model_validator

HHMM_RE = re.compile(r"^([01]\d|2[0-3]):([0-5]\d)$")


def _hhmm_to_minutes(val: str) -> int:
    m = HHMM_RE.match(val.strip())
    if not m:
        raise ValueError(f"Thời gian không hợp lệ '{val}', cần định dạng HH:MM (00:00–23:59)")
    return int(m.group(1)) * 60 + int(m.group(2))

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
    vad_silence_ms: int = Field(default=950, ge=300, le=5000)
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
    slot_morning_start: str = Field(default="05:00", pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")
    slot_noon_start: str = Field(default="11:00", pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")
    slot_afternoon_start: str = Field(default="14:00", pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")
    slot_evening_start: str = Field(default="18:00", pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")
    slot_night_start: str = Field(default="20:30", pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")

    @model_validator(mode="after")
    def validate_slot_order(self) -> "ParentSettings":
        mins = [
            _hhmm_to_minutes(self.slot_morning_start),
            _hhmm_to_minutes(self.slot_noon_start),
            _hhmm_to_minutes(self.slot_afternoon_start),
            _hhmm_to_minutes(self.slot_evening_start),
            _hhmm_to_minutes(self.slot_night_start),
        ]
        if not (mins[0] < mins[1] < mins[2] < mins[3] < mins[4]):
            raise ValueError("Các mốc khung giờ phải tăng dần: Sáng < Trưa < Chiều < Tối < Đêm")
        return self


class ParentSettingsUpdate(BaseModel):
    max_volume: Optional[int] = Field(default=None, ge=10, le=100)
    sleep_timer_minutes: Optional[int] = Field(default=None, ge=0, le=180)
    vad_silence_ms: Optional[int] = Field(default=None, ge=300, le=5000)
    vad_threshold: Optional[float] = Field(default=None, ge=0.001, le=1.0)
    strict_allowlist_only: Optional[bool] = None
    allowed_channels: Optional[list[str]] = None
    blocked_keywords: Optional[list[str]] = None
    active_skill: Optional[str] = None
    slot_morning_start: Optional[str] = Field(default=None, pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")
    slot_noon_start: Optional[str] = Field(default=None, pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")
    slot_afternoon_start: Optional[str] = Field(default=None, pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")
    slot_evening_start: Optional[str] = Field(default=None, pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")
    slot_night_start: Optional[str] = Field(default=None, pattern=r"^([01]\d|2[0-3]):([0-5]\d)$")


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
    slot_morning_start: str = "05:00"
    slot_noon_start: str = "11:00"
    slot_afternoon_start: str = "14:00"
    slot_evening_start: str = "18:00"
    slot_night_start: str = "20:30"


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
