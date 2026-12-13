"""Pydantic data models for API requests and responses."""

from __future__ import annotations

import re
from typing import Literal, Optional

from pydantic import BaseModel, Field, model_validator

HHMM_RE = re.compile(r"^([01]\d|2[0-3]):([0-5]\d)$")
TASK_ID_RE = re.compile(r"^[a-z0-9_-]{1,32}$")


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
    "retry",
]

TaskIcon = Literal["eat", "brush", "tidy", "bedtime", "star"]
TaskRunStatus = Literal["running", "pending_approval", "approved_good", "approved_bad", "cancelled"]
ApprovalOutcome = Literal["good", "bad", "cancel"]
ListeningBlockedReason = Literal["", "no_carrots", "daily_cap"]
ScreenRotation = Literal[0, 90, 180, 270]


class StoryInfo(BaseModel):
    id: str
    title: str
    channel: str = ""
    duration_sec: int = 0
    audio_url: str
    cached: bool = False
    size_bytes: int = 0


class WalletSnapshot(BaseModel):
    carrots: int = 0
    stars: int = 0
    stars_per_carrot: int = 5
    turns_used_today: int = 0
    daily_listening_cap: int = 6
    carrots_deducted_today: int = 0
    max_daily_deduction: int = 2
    onboarding_active: bool = True
    onboarding_days_left: int = 7
    onboarding_started_date: str = ""
    can_listen: bool = True
    listening_blocked_reason: ListeningBlockedReason = ""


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
    wallet: Optional[WalletSnapshot] = None
    blocked_reason: ListeningBlockedReason = ""
    turn_id: Optional[str] = None
    timings: Optional[dict[str, int]] = None


class TurnMetricsRequest(BaseModel):
    """Device-side stage timings for one voice turn, reported after first audio out."""

    turn_id: str = Field(default="", max_length=32)
    fw: str = Field(default="", max_length=24)
    capture_ms: int = Field(default=0, ge=0, le=600000)
    speech_ms: int = Field(default=0, ge=0, le=600000)
    stop_reason: str = Field(default="", max_length=16)
    wav_bytes: int = Field(default=0, ge=0, le=50_000_000)
    post_ms: int = Field(default=0, ge=0, le=600000)
    resp_to_audio_ms: int = Field(default=-1, ge=-1, le=600000)
    stop_to_audio_ms: int = Field(default=-1, ge=-1, le=600000)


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

    # Nhiệm vụ của Bé Thỏ (all configurable via Parent Web UI)
    preview_free_sec: int = Field(default=30, ge=5, le=300)
    max_previews_per_turn: int = Field(default=3, ge=0, le=10)
    stars_per_carrot: int = Field(default=5, ge=1, le=20)
    daily_listening_cap: int = Field(default=6, ge=1, le=30)
    max_daily_deduction: int = Field(default=2, ge=0, le=10)
    onboarding_days: int = Field(default=7, ge=0, le=30)
    onboarding_start_carrots: int = Field(default=5, ge=0, le=20)
    streak_bonus_days: int = Field(default=3, ge=2, le=14)
    streak_bonus_carrots: int = Field(default=1, ge=0, le=5)
    parent_confirm_hold_ms: int = Field(default=1500, ge=0, le=5000)
    screen_rotation: ScreenRotation = 90
    battery_dim_minutes: int = Field(default=1, ge=0, le=60)
    battery_sleep_minutes: int = Field(default=3, ge=0, le=180)
    battery_capacity_mah: int = Field(default=1100, ge=200, le=10000)
    max_episodes_per_series: int = Field(default=3, ge=0, le=50)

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

    preview_free_sec: Optional[int] = Field(default=None, ge=5, le=300)
    max_previews_per_turn: Optional[int] = Field(default=None, ge=0, le=10)
    stars_per_carrot: Optional[int] = Field(default=None, ge=1, le=20)
    daily_listening_cap: Optional[int] = Field(default=None, ge=1, le=30)
    max_daily_deduction: Optional[int] = Field(default=None, ge=0, le=10)
    onboarding_days: Optional[int] = Field(default=None, ge=0, le=30)
    onboarding_start_carrots: Optional[int] = Field(default=None, ge=0, le=20)
    streak_bonus_days: Optional[int] = Field(default=None, ge=2, le=14)
    streak_bonus_carrots: Optional[int] = Field(default=None, ge=0, le=5)
    parent_confirm_hold_ms: Optional[int] = Field(default=None, ge=0, le=5000)
    screen_rotation: Optional[ScreenRotation] = None
    battery_dim_minutes: Optional[int] = Field(default=None, ge=0, le=60)
    battery_sleep_minutes: Optional[int] = Field(default=None, ge=0, le=180)
    battery_capacity_mah: Optional[int] = Field(default=None, ge=200, le=10000)
    max_episodes_per_series: Optional[int] = Field(default=None, ge=0, le=50)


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


class SeriesCapPruneRemovedItem(BaseModel):
    id: str
    title: str
    series_key: str
    play_count: int = 0
    created_at: str = ""
    size_bytes: int = 0


class SeriesCapPruneResponse(BaseModel):
    ok: bool = True
    max_episodes_per_series: int
    removed_count: int = 0
    bytes_freed: int = 0
    total_cached_before: int = 0
    total_cached_after: int = 0
    series_before: dict[str, int] = Field(default_factory=dict)
    series_after: dict[str, int] = Field(default_factory=dict)
    removed: list[SeriesCapPruneRemovedItem] = Field(default_factory=list)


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


class BatteryTelemetry(BaseModel):
    present: bool = False
    percent: Optional[int] = None
    voltage_mv: Optional[int] = None
    charging: bool = False
    charge_done: bool = False
    usb_present: bool = False
    current_ma: Optional[int] = None
    time_to_empty_min: Optional[int] = None
    time_to_full_min: Optional[int] = None
    remaining_mah: Optional[int] = None
    full_charge_mah: Optional[int] = None
    design_capacity_mah: Optional[int] = None
    fw_version: str = ""
    mode: str = ""
    power_mode: str = "awake"
    last_power_event: str = ""
    last_power_event_at: str = ""
    last_sleep_avg_ma: Optional[int] = None
    updated_at: str = ""


class BatteryHistoryPoint(BaseModel):
    recorded_at: str
    present: bool
    percent: Optional[int] = None
    voltage_mv: Optional[int] = None
    charging: bool = False
    charge_done: bool = False
    usb_present: bool = False
    current_ma: Optional[int] = None


PowerEventKind = Literal["boot", "sleep", "wake", "poweroff", "critical_poweroff", "dim", "play_error"]


class PowerEventRequest(BaseModel):
    event: PowerEventKind
    power_mode: str = Field(default="awake", max_length=24)
    reason: str = Field(default="", max_length=128)
    fw: str = Field(default="", max_length=48)
    bat_present: Optional[bool] = None
    bat_pct: Optional[int] = Field(default=None, ge=0, le=100)
    bat_mv: Optional[int] = Field(default=None, ge=0, le=6000)
    bat_chg: Optional[bool] = None
    bat_ma: Optional[int] = Field(default=None, ge=-10000, le=10000)
    sleep_duration_sec: int = Field(default=0, ge=0, le=604800)
    sleep_avg_ma: int = Field(default=0, ge=-10000, le=10000)


class PowerEventEntry(BaseModel):
    id: int
    recorded_at: str
    event: str
    power_mode: str = ""
    reason: str = ""
    bat_pct: Optional[int] = None
    bat_mv: Optional[int] = None
    bat_ma: Optional[int] = None
    sleep_duration_sec: int = 0
    sleep_avg_ma: Optional[int] = None


class DeviceBatteryResponse(BaseModel):
    current: Optional[BatteryTelemetry] = None
    history: list[BatteryHistoryPoint] = Field(default_factory=list)
    power_events: list[PowerEventEntry] = Field(default_factory=list)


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
    preview_free_sec: int = 30
    max_previews_per_turn: int = 3
    stars_per_carrot: int = 5
    daily_listening_cap: int = 6
    parent_confirm_hold_ms: int = 1500
    screen_rotation: ScreenRotation = 90
    battery_dim_minutes: int = 1
    battery_sleep_minutes: int = 3
    battery_capacity_mah: int = 1100
    low_battery_tts_url: str = ""


class HealthResponse(BaseModel):
    status: str = "ok"
    version: str
    model: str
    stt_engine: str = ""
    stt_last_status: str = ""
    active_skill: str
    cached_stories: int
    ota_version: str = ""
    device_fw: str = ""
    battery: Optional[BatteryTelemetry] = None


class NextStoryRequest(BaseModel):
    exclude_id: Optional[str] = None
    free_preview: bool = False


class NextStoryResponse(BaseModel):
    ok: bool = True
    reply_text: str
    tts_url: str
    story: Optional[StoryInfo] = None
    wallet: Optional[WalletSnapshot] = None
    blocked_reason: ListeningBlockedReason = ""


# ---- Nhiệm vụ của Bé Thỏ (Missions, Wallet & History) ----


class TaskDefinition(BaseModel):
    id: str
    name: str
    icon: TaskIcon = "star"
    duration_min: int = Field(default=10, ge=0, le=240)
    reward_carrots: int = Field(default=1, ge=0, le=10)
    penalty_carrots: int = Field(default=1, ge=0, le=10)
    use_night_slot: bool = False
    tip: str = ""
    enabled: bool = True
    sort_order: int = 0
    current_streak: int = 0
    last_good_date: Optional[str] = None


class TaskDefinitionUpdate(BaseModel):
    name: Optional[str] = Field(default=None, min_length=1, max_length=60)
    icon: Optional[TaskIcon] = None
    duration_min: Optional[int] = Field(default=None, ge=0, le=240)
    reward_carrots: Optional[int] = Field(default=None, ge=0, le=10)
    penalty_carrots: Optional[int] = Field(default=None, ge=0, le=10)
    use_night_slot: Optional[bool] = None
    tip: Optional[str] = Field(default=None, max_length=200)
    enabled: Optional[bool] = None


class TaskRun(BaseModel):
    id: int
    task_id: str
    task_name: str
    task_icon: TaskIcon = "star"
    duration_sec: int
    remaining_sec: int = 0
    reward_carrots: int = 1
    penalty_carrots: int = 1
    status: TaskRunStatus
    started_at: str
    ends_at: str
    finished_at: Optional[str] = None
    approved_at: Optional[str] = None
    approved_by: Optional[str] = None
    started_by: str = "web"
    note: str = ""
    carrots_delta: int = 0
    streak_bonus: int = 0
    local_date: str = ""
    pending_minutes: int = 0


class LedgerEntry(BaseModel):
    id: int
    created_at: str
    local_date: str
    kind: str
    carrots_delta: int = 0
    stars_delta: int = 0
    carrots_after: int = 0
    stars_after: int = 0
    ref_task_run_id: Optional[int] = None
    story_id: Optional[str] = None
    story_title: Optional[str] = None
    actor: str = "system"
    note: str = ""


class TaskStartRequest(BaseModel):
    task_id: str = Field(..., min_length=1, max_length=32)
    duration_min_override: Optional[int] = Field(default=None, ge=1, le=240)


class TaskApproveRequest(BaseModel):
    outcome: ApprovalOutcome
    note: str = Field(default="", max_length=200)


class WalletAdjustRequest(BaseModel):
    delta: int = Field(..., ge=-20, le=20)
    note: str = Field(default="", max_length=200)


class ListeningCommitRequest(BaseModel):
    story_id: Optional[str] = Field(default=None, max_length=64)
    story_title: Optional[str] = Field(default=None, max_length=200)
    reason: str = Field(default="turn", max_length=40)


class ListeningCommitResponse(BaseModel):
    ok: bool = True
    allowed: bool = True
    blocked_reason: ListeningBlockedReason = ""
    wallet: WalletSnapshot


class ListeningCompleteRequest(BaseModel):
    story_id: Optional[str] = Field(default=None, max_length=64)
    story_title: Optional[str] = Field(default=None, max_length=200)
    duration_sec: int = Field(default=0, ge=0, le=7200)


class ListeningCompleteResponse(BaseModel):
    ok: bool = True
    star_awarded: bool = True
    carrot_converted: bool = False
    wallet: WalletSnapshot


class MissionRules(BaseModel):
    preview_free_sec: int = 30
    max_previews_per_turn: int = 3
    stars_per_carrot: int = 5
    daily_listening_cap: int = 6
    parent_confirm_hold_ms: int = 1500
    screen_rotation: ScreenRotation = 90
    battery_dim_minutes: int = 1
    battery_sleep_minutes: int = 3
    battery_capacity_mah: int = 1100
    max_daily_deduction: int = 2
    onboarding_days: int = 7
    streak_bonus_days: int = 3
    streak_bonus_carrots: int = 1


class DeviceMissionSyncResponse(BaseModel):
    wallet: WalletSnapshot
    tasks: list[TaskDefinition]
    active_run: Optional[TaskRun] = None
    pending_runs: list[TaskRun] = Field(default_factory=list)
    latest_result: Optional[TaskRun] = None
    suggested_task: Optional[TaskDefinition] = None
    rules: MissionRules


class DailySummaryItem(BaseModel):
    local_date: str
    tasks_good: int = 0
    tasks_bad: int = 0
    tasks_pending: int = 0
    carrots_earned: int = 0
    carrots_deducted: int = 0
    turns_used: int = 0
    stories_completed: int = 0
    stories: list[str] = Field(default_factory=list)


class ParentMissionOverviewResponse(BaseModel):
    wallet: WalletSnapshot
    tasks: list[TaskDefinition]
    active_run: Optional[TaskRun] = None
    pending_runs: list[TaskRun] = Field(default_factory=list)
    recent_runs: list[TaskRun] = Field(default_factory=list)
    recent_ledger: list[LedgerEntry] = Field(default_factory=list)
    daily_summaries: list[DailySummaryItem] = Field(default_factory=list)
    rules: MissionRules
