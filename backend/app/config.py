"""Application configuration loaded from environment variables."""

from __future__ import annotations

import os
from dataclasses import dataclass, field
from pathlib import Path


def _parse_csv(raw: str) -> list[str]:
    return [item.strip() for item in raw.split(",") if item.strip()]


@dataclass(frozen=True)
class AppConfig:
    stt_engine: str = "cohere_local"
    intent_engine: str = "rules"
    stt_base_url: str = "http://127.0.0.1:8421"
    stt_timeout_sec: float = 30.0
    gemini_api_key: str = field(default="", repr=False)
    gemini_stt_model: str = "gemini-transcribe-1"
    gemini_stt_timeout_sec: float = 6.0
    gemini_stt_languages: list[str] = field(default_factory=lambda: ["vi-VN"])
    ai_base_url: str = "http://127.0.0.1:8317/v1"
    ai_api_key: str = ""
    ai_model: str = "gemini-3.1-flash-lite"
    ai_fallback_models: list[str] = field(
        default_factory=lambda: ["gemini-3.5-flash-lite", "gemini-3-flash"]
    )
    ai_timeout_sec: float = 30.0
    device_token: str = ""
    host: str = "0.0.0.0"
    port: int = 8420
    data_dir: Path = Path("/data")
    tts_voice: str = "vi-VN-HoaiMyNeural"
    max_voice_bytes: int = 10 * 1024 * 1024
    max_ota_bytes: int = 16 * 1024 * 1024
    app_version: str = "1.4.5"
    tz_offset_hours: int = 7
    voice_debug_keep: int = 20
    silence_gate: bool = True

    @property
    def db_path(self) -> Path:
        return self.data_dir / "story_pal.db"

    @property
    def audio_cache_dir(self) -> Path:
        return self.data_dir / "cache" / "audio"

    @property
    def stories_meta_dir(self) -> Path:
        return self.data_dir / "cache" / "stories"

    @property
    def tts_cache_dir(self) -> Path:
        return self.data_dir / "cache" / "tts"

    @property
    def tmp_dir(self) -> Path:
        return self.data_dir / "cache" / "tmp"

    @property
    def voice_debug_dir(self) -> Path:
        return self.data_dir / "cache" / "voice_debug"

    @property
    def ota_dir(self) -> Path:
        return self.data_dir / "ota"

    def ensure_directories(self) -> None:
        for path in (
            self.data_dir,
            self.audio_cache_dir,
            self.stories_meta_dir,
            self.tts_cache_dir,
            self.tmp_dir,
            self.ota_dir,
            self.voice_debug_dir,
        ):
            path.mkdir(parents=True, exist_ok=True)

    @classmethod
    def from_env(cls) -> "AppConfig":
        fallbacks_raw = os.getenv(
            "AI_FALLBACK_MODELS", "gemini-3.5-flash-lite,gemini-3-flash"
        )
        return cls(
            stt_engine=os.getenv("STT_ENGINE", "cohere_local").strip(),
            intent_engine=os.getenv("INTENT_ENGINE", "rules").strip(),
            stt_base_url=os.getenv("STT_BASE_URL", "http://127.0.0.1:8421").rstrip("/"),
            stt_timeout_sec=float(os.getenv("STT_TIMEOUT_SEC", "30")),
            gemini_api_key=os.getenv("GEMINI_API_KEY", "").strip(),
            gemini_stt_model=os.getenv("GEMINI_STT_MODEL", "gemini-transcribe-1").strip(),
            gemini_stt_timeout_sec=float(os.getenv("GEMINI_STT_TIMEOUT_SEC", "6")),
            gemini_stt_languages=_parse_csv(os.getenv("GEMINI_STT_LANGUAGES", "vi-VN")),
            ai_base_url=os.getenv("AI_BASE_URL", "http://127.0.0.1:8317/v1").rstrip("/"),
            ai_api_key=os.getenv("AI_API_KEY", "").strip(),
            ai_model=os.getenv("AI_MODEL", "gemini-3.1-flash-lite").strip(),
            ai_fallback_models=_parse_csv(fallbacks_raw),
            ai_timeout_sec=float(os.getenv("AI_TIMEOUT_SEC", "30.0")),
            device_token=os.getenv("DEVICE_TOKEN", "").strip(),
            host=os.getenv("HOST", "0.0.0.0").strip(),
            port=int(os.getenv("PORT", "8420")),
            data_dir=Path(os.getenv("DATA_DIR", "/data")),
            tts_voice=os.getenv("TTS_VOICE", "vi-VN-HoaiMyNeural").strip(),
            max_voice_bytes=int(os.getenv("MAX_VOICE_BYTES", str(10 * 1024 * 1024))),
            max_ota_bytes=int(os.getenv("MAX_OTA_BYTES", str(16 * 1024 * 1024))),
            tz_offset_hours=int(os.getenv("TZ_OFFSET_HOURS", "7")),
            voice_debug_keep=int(os.getenv("VOICE_DEBUG_KEEP", "20")),
            silence_gate=os.getenv("SILENCE_GATE", "1").strip().lower() not in ("0", "false", "no"),
        )
