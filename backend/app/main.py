"""FastAPI entrypoint for Story Backend (ESP32 Story Pal)."""

from __future__ import annotations

import asyncio
import json
import logging
import os
import random
import secrets
import time
import uuid
from collections import defaultdict, deque
from contextlib import asynccontextmanager
from pathlib import Path
from typing import Any, Optional

from fastapi import Depends, FastAPI, File, Form, Header, HTTPException, Query, Request, Response, UploadFile
from fastapi.responses import FileResponse, JSONResponse
from pydantic import ValidationError
from starlette.requests import ClientDisconnect

from .ai_client import AIClient, AIClientError
from .config import AppConfig
from .intent_rules import parse_intent
from .missions import MissionService
from .stt_client import LocalSTTClient
from .gemini_stt import FallbackSTT, GeminiTranscribeClient
from .models import (
    BatteryTelemetry,
    CachedStoryItem,
    DailySummaryItem,
    DeviceBatteryResponse,
    DeviceConfigResponse,
    DeviceMissionSyncResponse,
    HealthResponse,
    HistoryEntry,
    ListeningCommitRequest,
    ListeningCommitResponse,
    ListeningCompleteRequest,
    ListeningCompleteResponse,
    NextStoryRequest,
    NextStoryResponse,
    OtaMetadata,
    ParentMissionOverviewResponse,
    ParentSettings,
    ParentSettingsUpdate,
    PowerEventEntry,
    PowerEventRequest,
    SeriesCapPruneRemovedItem,
    SeriesCapPruneResponse,
    StoryInfo,
    TaskApproveRequest,
    TaskDefinition,
    TaskDefinitionUpdate,
    TaskRun,
    TaskStartRequest,
    TurnMetricsRequest,
    VoiceTurnResponse,
    WalletAdjustRequest,
    WalletSnapshot,
)
from .ota import OTAManager
from .skills import FairyTaleSkill, SkillDependencies, SkillRegistry
from .storage import Storage
from .story_selector import (
    count_series_episodes,
    extract_story_series_key,
    plan_series_cap_pruning,
    format_announcement_title,
    select_next_story,
    spoken_story_title,
)
from .streaming import (
    SAFE_ID_RE,
    build_progressive_response,
    build_range_response,
    resolve_safe_media_path,
    resolve_safe_media_paths,
)
from .wav_utils import analyze_wav_speech
from .tts import STANDARD_ACTION_REPLIES, TTSService, build_prewarm_phrases
from .youtube import (
    YouTubeSafeResolver,
    _contains_blocked_keyword,
    fold_vietnamese,
    matches_allowlist,
)

from .story_catalog import CURATED_FAIRY_TALES

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s %(levelname)s [%(name)s] %(message)s",
)
logger = logging.getLogger(__name__)

WEB_DIR = (Path(__file__).resolve().parent.parent / "web").resolve()
STATIC_ALLOWLIST: dict[str, tuple[str, str]] = {
    "style.css": ("static/style.css", "text/css; charset=utf-8"),
    "app.js": ("static/app.js", "application/javascript; charset=utf-8"),
}


class SlidingWindowRateLimiter:
    """Lightweight per-client IP rate limiter."""

    def __init__(self, max_requests: int = 180, window_sec: float = 60.0) -> None:
        self.max_requests = max_requests
        self.window_sec = window_sec
        self._hits: dict[str, deque[float]] = defaultdict(deque)

    def check(self, client_key: str) -> bool:
        now = time.monotonic()
        bucket = self._hits[client_key]
        cutoff = now - self.window_sec
        while bucket and bucket[0] < cutoff:
            bucket.popleft()
        if len(bucket) >= self.max_requests:
            return False
        bucket.append(now)
        return True


def _is_valid_wav(data: bytes) -> bool:
    return len(data) >= 44 and data[:4] == b"RIFF" and data[8:12] == b"WAVE"


def create_app(
    *,
    config: Optional[AppConfig] = None,
    ai_client: Optional[AIClient] = None,
    stt_client: Optional[LocalSTTClient] = None,
    gemini_stt_client: Optional[Any] = None,
    youtube_resolver: Optional[YouTubeSafeResolver] = None,
    tts_service: Optional[TTSService] = None,
    mission_service: Optional[MissionService] = None,
    enable_prewarm: Optional[bool] = None,
) -> FastAPI:
    cfg = config or AppConfig.from_env()
    cfg.ensure_directories()
    if (cfg.stt_engine, cfg.intent_engine) not in (
        ("cohere_local", "rules"), ("gemini_transcribe", "rules"), ("gemini", "gemini")
    ):
        raise ValueError(
            "Use STT_ENGINE=cohere_local|gemini_transcribe / INTENT_ENGINE=rules or gemini / gemini"
        )
    storage = Storage(cfg.db_path)

    def _stt_vocabulary() -> list[str]:
        terms: list[str] = []
        for item in storage.list_stories():
            terms.append(format_announcement_title(item.title, channel=item.channel))
            terms.extend(h.strip() for h in item.query_hint.split("|") if h.strip())
        return terms

    # An explicitly supplied legacy client remains a supported injection point.
    use_local = cfg.stt_engine in ("cohere_local", "gemini_transcribe") and ai_client is None
    stt: Optional[Any] = None
    stt_engine_label = "gemini_audio_llm"
    if use_local:
        local_stt = stt_client or LocalSTTClient(cfg.stt_base_url, cfg.stt_timeout_sec)
        stt, stt_engine_label = local_stt, "cohere_local"
        if cfg.stt_engine == "gemini_transcribe":
            if gemini_stt_client is None and not cfg.gemini_api_key:
                logger.warning("STT_ENGINE=gemini_transcribe but GEMINI_API_KEY is missing; using cohere_local")
                stt_engine_label = "cohere_local (gemini_transcribe: no key)"
            else:
                primary = gemini_stt_client or GeminiTranscribeClient(
                    cfg.gemini_api_key,
                    model=cfg.gemini_stt_model,
                    language_codes=cfg.gemini_stt_languages,
                    timeout_sec=cfg.gemini_stt_timeout_sec,
                    vocabulary=_stt_vocabulary,
                )
                stt = FallbackSTT(primary, local_stt, primary_name="gemini_transcribe", fallback_name="cohere_local")
                stt_engine_label = "gemini_transcribe"
    logger.info("Voice STT engine: %s", stt_engine_label)

    missions = mission_service or MissionService(storage, tz_offset_hours=cfg.tz_offset_hours)
    ota_manager = OTAManager(cfg.ota_dir, max_bytes=cfg.max_ota_bytes)
    ai = ai_client or AIClient(
        base_url=cfg.ai_base_url,
        api_key=cfg.ai_api_key,
        primary_model=cfg.ai_model,
        fallback_models=cfg.ai_fallback_models,
        timeout_sec=cfg.ai_timeout_sec,
    )
    yt = youtube_resolver or YouTubeSafeResolver(
        storage=storage,
        audio_dir=cfg.audio_cache_dir,
        stories_meta_dir=cfg.stories_meta_dir,
        tmp_dir=cfg.tmp_dir,
    )
    tts = tts_service or TTSService(cfg.tts_cache_dir, voice=cfg.tts_voice)
    should_prewarm = (tts_service is None) if enable_prewarm is None else enable_prewarm

    registry = SkillRegistry(default_skill_id="fairy_tale")
    registry.register(FairyTaleSkill())

    limiter = SlidingWindowRateLimiter(max_requests=360, window_sec=60.0)

    def _unlink_story_files(story_id: str) -> int:
        freed = 0
        for base_dir, ext in (
            (cfg.audio_cache_dir, ".mp3"),
            (cfg.audio_cache_dir, ".mp3.part"),
            (cfg.stories_meta_dir, ".json"),
        ):
            resolved_base = base_dir.resolve()
            target = (resolved_base / f"{story_id}{ext}").resolve()
            if str(target).startswith(str(resolved_base) + os.sep) and target.is_file():
                try:
                    if ext == ".mp3":
                        freed += target.stat().st_size
                    target.unlink()
                except OSError:
                    pass
        return freed

    def _enforce_series_cap_impl(max_per_series: Optional[int] = None) -> SeriesCapPruneResponse:
        cap = (
            int(max_per_series)
            if max_per_series is not None
            else int(storage.get_settings().max_episodes_per_series)
        )
        all_stories = storage.list_stories()
        series_before = count_series_episodes(all_stories)
        kept, to_remove = plan_series_cap_pruning(all_stories, cap)
        removed_items: list[SeriesCapPruneRemovedItem] = []
        bytes_freed = 0
        for item in to_remove:
            if hasattr(yt, "cancel_job"):
                yt.cancel_job(item.id)
            deleted = storage.delete_story(item.id)
            disk_freed = _unlink_story_files(item.id)
            freed = disk_freed if disk_freed > 0 else int(item.size_bytes)
            if deleted is not None:
                bytes_freed += freed
                skey = extract_story_series_key(item.title, channel=item.channel) or item.id
                removed_items.append(
                    SeriesCapPruneRemovedItem(
                        id=item.id,
                        title=item.title,
                        series_key=skey,
                        play_count=item.play_count,
                        created_at=item.created_at,
                        size_bytes=freed,
                    )
                )
                logger.info(
                    "Series cap (%d) removed %s [series=%s, plays=%d, created=%s, bytes=%d]: %s",
                    cap,
                    item.id,
                    skey,
                    item.play_count,
                    item.created_at,
                    freed,
                    item.title,
                )
        remaining = storage.list_stories()
        series_after = count_series_episodes(remaining)
        if removed_items:
            logger.info(
                "Series cap enforcement (cap=%d) removed %d episode(s), freed %.2f MB (%d -> %d cached)",
                cap,
                len(removed_items),
                bytes_freed / (1024 * 1024),
                len(all_stories),
                len(remaining),
            )
        return SeriesCapPruneResponse(
            ok=True,
            max_episodes_per_series=cap,
            removed_count=len(removed_items),
            bytes_freed=bytes_freed,
            total_cached_before=len(all_stories),
            total_cached_after=len(remaining),
            series_before=series_before,
            series_after=series_after,
            removed=removed_items,
        )

    @asynccontextmanager
    async def lifespan(_app: FastAPI):
        if hasattr(yt, "cleanup_orphan_parts"):
            yt.cleanup_orphan_parts()
        _enforce_series_cap_impl()
        prewarm_task: Optional[asyncio.Task[Any]] = None
        if should_prewarm and hasattr(tts, "prewarm"):
            # Fixed replies + one announcement per cached story title, so cached plays
            # and repeats never wait on a cold Edge TTS call.
            story_titles = [
                spoken_story_title(item.title, channel=item.channel)
                for item in storage.list_stories()
            ]
            phrases = build_prewarm_phrases(CURATED_FAIRY_TALES, story_titles)
            prewarm_task = asyncio.create_task(
                tts.prewarm(phrases, concurrency=2),
                name="tts_prewarm",
            )
        try:
            yield
        finally:
            if prewarm_task is not None and not prewarm_task.done():
                prewarm_task.cancel()
                await asyncio.gather(prewarm_task, return_exceptions=True)
            if hasattr(yt, "aclose"):
                await yt.aclose()
            if hasattr(ai, "aclose"):
                await ai.aclose()
            if stt is not None:
                await stt.aclose()

    app = FastAPI(
        title="ESP32 Story Pal Backend",
        version=cfg.app_version,
        docs_url=None,
        redoc_url=None,
        lifespan=lifespan,
    )
    app.state.config = cfg
    app.state.storage = storage
    app.state.missions = missions
    app.state.ota = ota_manager
    app.state.ai = ai
    app.state.stt = stt
    app.state.youtube = yt
    app.state.tts = tts
    app.state.skills = registry

    @app.middleware("http")
    async def security_and_rate_limit_middleware(request: Request, call_next: Any) -> Response:
        client_ip = request.client.host if request.client else "unknown"
        if request.url.path.startswith("/api/") and not limiter.check(client_ip):
            return JSONResponse(
                status_code=429,
                content={"detail": "Too many requests"},
            )

        response = await call_next(request)
        response.headers.setdefault("X-Content-Type-Options", "nosniff")
        response.headers.setdefault("X-Frame-Options", "DENY")
        response.headers.setdefault("Referrer-Policy", "same-origin")
        response.headers.setdefault(
            "Permissions-Policy", "camera=(), microphone=(), geolocation=()"
        )
        response.headers.setdefault(
            "Content-Security-Policy",
            "default-src 'self'; script-src 'self'; style-src 'self'; "
            "img-src 'self' data:; media-src 'self'; connect-src 'self'; "
            "object-src 'none'; frame-ancestors 'none'; base-uri 'self'",
        )
        return response

    def verify_device_token(
        x_device_token: Optional[str] = Header(default=None, alias="X-Device-Token"),
    ) -> None:
        expected = cfg.device_token
        if not expected:
            return
        if not x_device_token or not secrets.compare_digest(x_device_token.strip(), expected):
            raise HTTPException(status_code=401, detail="Invalid or missing X-Device-Token")

    # ---- Health & Device Endpoints ----

    def _parse_bool_flag(raw: Optional[str]) -> bool:
        if raw is None:
            return False
        return raw.strip().lower() in ("1", "true", "yes", "on")

    def _record_battery_from_query(
        *,
        fw: str = "",
        mode: str = "",
        pm: str = "",
        bat_present: Optional[str] = None,
        bat_pct: Optional[int] = None,
        bat_mv: Optional[int] = None,
        bat_chg: Optional[str] = None,
        bat_full: Optional[str] = None,
        bat_usb: Optional[str] = None,
        bat_ma: Optional[int] = None,
        bat_tte: Optional[int] = None,
        bat_ttf: Optional[int] = None,
        bat_rem: Optional[int] = None,
        bat_fcc: Optional[int] = None,
        bat_dc: Optional[int] = None,
    ) -> Optional[BatteryTelemetry]:
        if bat_present is None:
            return None
        present = _parse_bool_flag(bat_present)
        charging = _parse_bool_flag(bat_chg)
        charge_done = _parse_bool_flag(bat_full)
        usb_present = _parse_bool_flag(bat_usb) if bat_usb is not None else (not present or charging or charge_done)
        snap, logged = storage.record_battery_telemetry(
            present=present,
            percent=bat_pct if (present and bat_pct is not None and 0 <= bat_pct <= 100) else None,
            voltage_mv=bat_mv if (bat_mv is not None and 0 <= bat_mv <= 6000) else None,
            charging=charging if present else False,
            charge_done=charge_done if present else False,
            usb_present=usb_present,
            current_ma=bat_ma if (bat_ma is not None and -10000 <= bat_ma <= 10000) else None,
            time_to_empty_min=bat_tte if (bat_tte is not None and 0 <= bat_tte <= 10000) else None,
            time_to_full_min=bat_ttf if (bat_ttf is not None and 0 <= bat_ttf <= 10000) else None,
            remaining_mah=bat_rem if (bat_rem is not None and 0 <= bat_rem <= 20000) else None,
            full_charge_mah=bat_fcc if (bat_fcc is not None and 0 < bat_fcc <= 20000) else None,
            design_capacity_mah=bat_dc if (bat_dc is not None and 0 < bat_dc <= 20000) else None,
            fw_version=fw,
            mode=mode,
            power_mode=pm,
        )
        if logged:
            logger.info(
                "Device battery telemetry: fw=%s pm=%s present=%s pct=%s mv=%s chg=%s full=%s usb=%s ma=%s rem=%s fcc=%s dc=%s",
                snap.fw_version or "-",
                snap.power_mode or "-",
                snap.present,
                snap.percent,
                snap.voltage_mv,
                snap.charging,
                snap.charge_done,
                snap.usb_present,
                snap.current_ma,
                snap.remaining_mah,
                snap.full_charge_mah,
                snap.design_capacity_mah,
            )
        return snap

    @app.get("/api/health", response_model=HealthResponse)
    async def health() -> HealthResponse:
        settings = storage.get_settings()
        ota_meta = ota_manager.get_latest()
        bat = storage.get_latest_battery()
        return HealthResponse(
            status="ok",
            version=cfg.app_version,
            model=(
                f"{cfg.gemini_stt_model} (fallback cohere-transcribe-2.0) + rules"
                if isinstance(stt, FallbackSTT)
                else "CohereLabs/cohere-transcribe-2.0 + rules" if stt is not None else cfg.ai_model
            ),
            stt_engine=stt_engine_label,
            stt_last_engine=getattr(stt, "last_engine", stt_engine_label) if stt is not None else "",
            active_skill=settings.active_skill,
            cached_stories=storage.count_stories(),
            ota_version=ota_meta.version if ota_meta.available else "",
            device_fw=bat.fw_version if bat else "",
            battery=bat,
        )

    @app.get(
        "/api/device/config",
        response_model=DeviceConfigResponse,
        dependencies=[Depends(verify_device_token)],
    )
    async def get_device_config(
        fw: str = Query(default="", max_length=48),
        mode: str = Query(default="", max_length=24),
        pm: str = Query(default="", max_length=24),
        bat_present: Optional[str] = Query(default=None),
        bat_pct: Optional[int] = Query(default=None),
        bat_mv: Optional[int] = Query(default=None),
        bat_chg: Optional[str] = Query(default=None),
        bat_full: Optional[str] = Query(default=None),
        bat_usb: Optional[str] = Query(default=None),
        bat_ma: Optional[int] = Query(default=None),
        bat_tte: Optional[int] = Query(default=None),
        bat_ttf: Optional[int] = Query(default=None),
        bat_rem: Optional[int] = Query(default=None),
        bat_fcc: Optional[int] = Query(default=None),
        bat_dc: Optional[int] = Query(default=None),
    ) -> DeviceConfigResponse:
        _record_battery_from_query(
            fw=fw,
            mode=mode,
            pm=pm,
            bat_present=bat_present,
            bat_pct=bat_pct,
            bat_mv=bat_mv,
            bat_chg=bat_chg,
            bat_full=bat_full,
            bat_usb=bat_usb,
            bat_ma=bat_ma,
            bat_tte=bat_tte,
            bat_ttf=bat_ttf,
            bat_rem=bat_rem,
            bat_fcc=bat_fcc,
            bat_dc=bat_dc,
        )
        settings = storage.get_settings()
        ota_meta = ota_manager.get_latest()
        low_bat_tts_url = ""
        low_phrase = STANDARD_ACTION_REPLIES.get("low_battery", "")
        if low_phrase:
            if hasattr(tts, "is_cached") and hasattr(tts, "compute_id") and tts.is_cached(low_phrase):
                low_bat_tts_url = f"/api/tts/{tts.compute_id(low_phrase)}.mp3"
            else:
                low_bat_tts_url = await _synthesize_best_effort(low_phrase)
        return DeviceConfigResponse(
            max_volume=settings.max_volume,
            sleep_timer_minutes=settings.sleep_timer_minutes,
            vad_silence_ms=settings.vad_silence_ms,
            vad_threshold=settings.vad_threshold,
            active_skill=settings.active_skill,
            ota_version=ota_meta.version if ota_meta.available else "",
            slot_morning_start=settings.slot_morning_start,
            slot_noon_start=settings.slot_noon_start,
            slot_afternoon_start=settings.slot_afternoon_start,
            slot_evening_start=settings.slot_evening_start,
            slot_night_start=settings.slot_night_start,
            preview_free_sec=settings.preview_free_sec,
            max_previews_per_turn=settings.max_previews_per_turn,
            stars_per_carrot=settings.stars_per_carrot,
            daily_listening_cap=settings.daily_listening_cap,
            parent_confirm_hold_ms=settings.parent_confirm_hold_ms,
            screen_rotation=settings.screen_rotation,
            battery_dim_minutes=settings.battery_dim_minutes,
            battery_sleep_minutes=settings.battery_sleep_minutes,
            battery_capacity_mah=settings.battery_capacity_mah,
            low_battery_tts_url=low_bat_tts_url,
        )

    def _real_story_id(story_id: Optional[str]) -> Optional[str]:
        mapper = getattr(yt, "real_story_id", None)
        return mapper(story_id) if mapper is not None else story_id

    async def _synthesize_best_effort(text: str) -> str:
        try:
            tts_id, _ = await tts.synthesize(text)
            return f"/api/tts/{tts_id}.mp3"
        except Exception as exc:
            logger.warning("TTS unavailable for '%s': %s", text[:40], exc)
            return ""

    def _blocked_reply_text(wallet: WalletSnapshot) -> str:
        if wallet.listening_blocked_reason == "daily_cap":
            return (
                f"Hôm nay bé nghe đủ {wallet.daily_listening_cap} lượt rồi! "
                "Bé nghỉ ngơi rồi ngày mai nghe tiếp nha!"
            )
        return "Hết cà rốt rồi! Bé làm nhiệm vụ để có thêm cà rốt nhé!"

    turn_log = logging.getLogger("app.turn")

    def _save_voice_debug(turn_id: str, wav_bytes: bytes, meta: dict[str, Any]) -> None:
        """Keep the last N uploaded WAVs (+ timing/LLM meta) for replay & recognition debugging."""
        keep = cfg.voice_debug_keep
        if keep <= 0:
            return
        try:
            d = cfg.voice_debug_dir
            d.mkdir(parents=True, exist_ok=True)
            stamp = time.strftime("%Y%m%d-%H%M%S")
            (d / f"{stamp}_{turn_id}.wav").write_bytes(wav_bytes)
            (d / f"{stamp}_{turn_id}.json").write_text(
                json.dumps(meta, ensure_ascii=False, indent=1), encoding="utf-8"
            )
            wavs = sorted(d.glob("*.wav"))
            for old in wavs[: max(0, len(wavs) - keep)]:
                old.unlink(missing_ok=True)
                old.with_suffix(".json").unlink(missing_ok=True)
        except OSError as exc:
            logger.debug("voice debug save failed: %s", exc)

    @app.post(
        "/api/voice/turn",
        response_model=VoiceTurnResponse,
        dependencies=[Depends(verify_device_token)],
    )
    async def voice_turn(
        request: Request,
        response: Response,
        free_preview: bool = Query(default=False),
        dry_run: bool = Query(default=False),
    ) -> VoiceTurnResponse:
        """One voice turn. ``dry_run=1`` (replay/bench) skips history, debug capture & wallet gating."""
        started = time.perf_counter()
        turn_id = uuid.uuid4().hex[:10]
        timings: dict[str, int] = {}

        def _mark(stage: str, since: float) -> float:
            now = time.perf_counter()
            timings[stage] = int((now - since) * 1000)
            return now

        content_type = (request.headers.get("content-type") or "").lower()

        wav_bytes = b""
        try:
            if "multipart/form-data" in content_type:
                form = await request.form()
                upload = form.get("audio") or form.get("file")
                if upload is None:
                    for value in form.values():
                        if hasattr(value, "read"):
                            upload = value
                            break
                if upload is None or not hasattr(upload, "read"):
                    raise HTTPException(status_code=400, detail="Missing audio file in multipart form")
                wav_bytes = await upload.read(cfg.max_voice_bytes + 1)
            else:
                body = await request.body()
                wav_bytes = body
        except ClientDisconnect:
            elapsed_ms = int((time.perf_counter() - started) * 1000)
            logger.warning(
                "Voice turn client disconnected mid-upload: turn=%s fw=%s content_length=%s elapsed=%dms",
                turn_id,
                request.headers.get("x-sp-fw", ""),
                request.headers.get("content-length", ""),
                elapsed_ms,
            )
            return JSONResponse(status_code=499, content={"ok": False, "error": "client_disconnected"})
        t = _mark("upload", started)

        if not wav_bytes:
            raise HTTPException(status_code=400, detail="Empty audio payload")
        if len(wav_bytes) > cfg.max_voice_bytes:
            raise HTTPException(status_code=413, detail="Audio payload exceeds maximum size")
        if not _is_valid_wav(wav_bytes):
            raise HTTPException(status_code=400, detail="Invalid WAV audio header")

        stats = analyze_wav_speech(wav_bytes)
        t = _mark("analyze", t)
        hdr = request.headers
        dev_info = {
            "fw": hdr.get("x-sp-fw", ""),
            "cap": hdr.get("x-sp-cap-ms", ""),
            "speech": hdr.get("x-sp-speech-ms", ""),
            "stop": hdr.get("x-sp-stop", ""),
            "vad": hdr.get("x-sp-vad", ""),
            "raw_bytes": hdr.get("x-sp-raw-bytes", ""),
        }

        settings = storage.get_settings()
        skill = registry.get(settings.active_skill)
        context = {"blocked_keywords": settings.blocked_keywords}
        system_prompt = skill.build_system_prompt(context)

        raw_ai_output = ""
        model_used = "-"
        decision = None
        timings["stt"] = 0
        if cfg.silence_gate and not stats.has_speech:
            # Silence / tap-only clip: answer instantly instead of spending ~3 s on the LLM.
            raw_ai_output = '{"safe":true,"transcript":"","action":"retry"}'
            model_used = "silence_gate"
            timings["llm"] = 0
        elif stt is not None:
            try:
                if isinstance(stt, FallbackSTT):
                    transcript, stt_used = await stt.transcribe_with_engine(wav_bytes)
                else:
                    transcript, stt_used = await stt.transcribe(wav_bytes), "cohere_local"
            except AIClientError as exc:
                _mark("stt", t)
                turn_log.error("turn id=%s FAILED stt_error engine=%s upload=%d stt_ms=%d total=%d: %s", turn_id, stt_engine_label, timings["upload"], timings["stt"], int((time.perf_counter() - started) * 1000), exc)
                raise HTTPException(status_code=502, detail="Local speech service temporarily unavailable") from exc
            t = _mark("stt", t)
            decision = parse_intent(transcript, stories=storage.list_stories(), blocked_keywords=settings.blocked_keywords)
            t = _mark("intent", t)
            model_used = f"{stt_used}/rules"
            logger.info("turn id=%s stt engine=%s stt_ms=%d", turn_id, stt_used, timings["stt"])
        else:
            try:
                raw_ai_output, model_used = await ai.infer_audio_turn(
                    wav_bytes=wav_bytes,
                    system_prompt=system_prompt,
                )
            except AIClientError as exc:
                logger.error("Voice turn AI failure: %s", exc)
                turn_log.info(
                    "turn id=%s FAILED llm_error upload=%d bytes=%d audio_ms=%d",
                    turn_id, timings.get("upload", 0), len(wav_bytes), stats.duration_ms,
                )
                raise HTTPException(status_code=502, detail="AI service temporarily unavailable")
            t = _mark("llm", t)

        if decision is None:
            decision = skill.parse_and_validate(raw_ai_output, context)
        t = time.perf_counter()

        def _finish(result: VoiceTurnResponse, *, extra: str = "") -> VoiceTurnResponse:
            total_ms = int((time.perf_counter() - started) * 1000)
            timings["total"] = total_ms
            result.latency_ms = total_ms
            result.turn_id = turn_id
            result.timings = dict(timings)
            response.headers["X-Turn-Id"] = turn_id
            turn_log.info(
                "turn id=%s total=%d upload=%d stt_ms=%d llm=%d story=%d tts=%d action=%s model=%s "
                "bytes=%d audio_ms=%d voiced_ms=%d max_rms=%.0f dev_fw=%s dev_cap=%s "
                "dev_speech=%s dev_stop=%s dev_vad=%s dev_raw=%s dry=%d%s transcript=%r",
                turn_id, total_ms, timings.get("upload", 0), timings.get("stt", 0), timings.get("llm", 0),
                timings.get("story", 0), timings.get("tts", 0), result.action, model_used,
                len(wav_bytes), stats.duration_ms, stats.voiced_ms, stats.max_rms,
                dev_info["fw"] or "-", dev_info["cap"] or "-", dev_info["speech"] or "-",
                dev_info["stop"] or "-", dev_info["vad"] or "-", dev_info["raw_bytes"] or "-",
                1 if dry_run else 0, extra, (result.transcript or "")[:80],
            )
            if not dry_run:
                storage.add_history(
                    transcript=result.transcript,
                    action=result.action,
                    safe=result.safe,
                    reply_text=result.reply_text,
                    story_id=result.story.id if result.story else None,
                    story_title=result.story.title if result.story else None,
                    skill_id=skill.id,
                    latency_ms=total_ms,
                )
                _save_voice_debug(
                    turn_id,
                    wav_bytes,
                    {
                        "turn_id": turn_id,
                        "timings": timings,
                        "model": model_used,
                        "raw_ai_output": raw_ai_output[:1000],
                        "action": result.action,
                        "transcript": result.transcript,
                        "audio_ms": stats.duration_ms,
                        "voiced_ms": stats.voiced_ms,
                        "max_rms": round(stats.max_rms, 1),
                        "noise_floor": round(stats.noise_floor, 1),
                        "device": dev_info,
                    },
                )
            return result

        # Enforce carrot wallet & daily listening cap on story-starting voice requests
        wallet = missions.get_wallet()
        if (
            decision.safe
            and decision.action in ("play_story", "next")
            and not free_preview
            and not dry_run
            and not wallet.can_listen
        ):
            blocked_reply = _blocked_reply_text(wallet)
            tts_url = await _synthesize_best_effort(blocked_reply)
            _mark("tts", t)
            return _finish(
                VoiceTurnResponse(
                    ok=True,
                    safe=True,
                    mood="encourage",
                    transcript=decision.transcript,
                    action=decision.action,
                    reply_text=blocked_reply,
                    tts_url=tts_url,
                    story=None,
                    wallet=wallet,
                    blocked_reason=wallet.listening_blocked_reason,
                ),
                extra=" blocked=1",
            )

        deps = SkillDependencies(
            storage=storage,
            youtube=yt,
            tts=tts,
            settings=settings,
        )
        result = await skill.execute(decision, deps)
        # The skill reports its own story/tts split when it has one; otherwise attribute to tts.
        if result.timings:
            timings.update(result.timings)
        else:
            _mark("tts", t)
        result.wallet = wallet
        return _finish(result)

    @app.post(
        "/api/device/turn_metrics",
        dependencies=[Depends(verify_device_token)],
    )
    async def device_turn_metrics(body: TurnMetricsRequest) -> dict[str, bool]:
        """Device-side half of the per-turn timing line (VAD stop -> first audio out)."""
        turn_log.info(
            "turn_device id=%s fw=%s capture=%d speech=%d stop=%s wav=%d post=%d "
            "resp_to_audio=%d stop_to_audio=%d",
            body.turn_id or "-", body.fw or "-", body.capture_ms, body.speech_ms,
            body.stop_reason or "-", body.wav_bytes, body.post_ms,
            body.resp_to_audio_ms, body.stop_to_audio_ms,
        )
        return {"ok": True}

    @app.post(
        "/api/story/next",
        response_model=NextStoryResponse,
        dependencies=[Depends(verify_device_token)],
    )
    async def next_story(
        payload: Optional[NextStoryRequest] = None,
        exclude_id: Optional[str] = Query(default=None),
    ) -> NextStoryResponse:
        started = time.perf_counter()
        excl = (payload.exclude_id if payload and payload.exclude_id else exclude_id or "").strip()
        excl = _real_story_id(excl) or ""
        free_preview = bool(payload.free_preview) if payload else False
        settings = storage.get_settings()

        wallet = missions.get_wallet()
        if not free_preview and not wallet.can_listen:
            blocked_reply = _blocked_reply_text(wallet)
            tts_url = await _synthesize_best_effort(blocked_reply)
            return NextStoryResponse(
                ok=False,
                reply_text=blocked_reply,
                tts_url=tts_url,
                story=None,
                wallet=wallet,
                blocked_reason=wallet.listening_blocked_reason,
            )

        # Standardized reply maximizes 0 ms TTS cache hits on /api/story/next
        reply_text = STANDARD_ACTION_REPLIES["next"]

        # 1. Fast path: smart non-repeating selection across cached stories
        all_stories = storage.list_stories()
        all_stories_by_id = {item.id: item for item in all_stories}
        valid_cached = []
        excluded_titles_folded: list[str] = []
        for item in all_stories:
            if excl and item.id == excl:
                excluded_titles_folded.append(fold_vietnamese(f"{item.title} {item.query_hint}"))
            mp3_path = cfg.audio_cache_dir / f"{item.id}.mp3"
            if not mp3_path.is_file() or mp3_path.stat().st_size == 0:
                continue
            if settings.strict_allowlist_only and not matches_allowlist(
                item.channel, "", settings.allowed_channels
            ):
                continue
            title_lower = f"{item.title} {item.channel}".lower()
            if _contains_blocked_keyword(
                title_lower, fold_vietnamese(title_lower), settings.blocked_keywords
            ):
                continue
            valid_cached.append(item)

        recent_history = storage.list_recent_played_stories(limit=30)
        for _, hist_title in recent_history[:10]:
            if hist_title:
                excluded_titles_folded.append(fold_vietnamese(hist_title))

        chosen_story: Optional[StoryInfo] = None
        tts_url = ""
        selected = select_next_story(
            valid_cached,
            exclude_id=excl,
            recent_history=recent_history,
            all_stories_by_id=all_stories_by_id,
        )
        if selected is not None:
            picked = storage.mark_story_played(selected.id) or selected
            chosen_story = StoryInfo(
                id=picked.id,
                title=picked.title,
                channel=picked.channel,
                duration_sec=picked.duration_sec,
                audio_url=picked.audio_url,
                cached=True,
                size_bytes=picked.size_bytes,
            )
            try:
                tts_id, _ = await tts.synthesize(reply_text)
                tts_url = f"/api/tts/{tts_id}.mp3"
            except Exception as exc:
                logger.warning("TTS unavailable on /api/story/next, continuing directly to story: %s", exc)
        else:
            # 2. Cold discovery: synthesize TTS in parallel with YouTube search/transcode
            async def _discover_next() -> Optional[StoryInfo]:
                tales = list(CURATED_FAIRY_TALES)
                random.shuffle(tales)
                for tale in tales:
                    tale_folded = fold_vietnamese(tale)
                    if any(tale_folded in ex for ex in excluded_titles_folded if ex):
                        continue
                    resolved = await yt.resolve_story(query=tale, settings=settings)
                    if resolved and resolved.id != excl:
                        return resolved
                return None

            async def _safe_tts() -> str:
                try:
                    tid, _ = await tts.synthesize(reply_text)
                    return f"/api/tts/{tid}.mp3"
                except Exception as exc:
                    logger.warning("TTS unavailable on /api/story/next cold path: %s", exc)
                    return ""

            chosen_story, tts_url = await asyncio.gather(_discover_next(), _safe_tts())

        if chosen_story is None:
            raise HTTPException(status_code=404, detail="Không tìm thấy truyện cổ tích khác")

        latency_ms = int((time.perf_counter() - started) * 1000)

        storage.add_history(
            transcript="[Nút chuyển truyện khác]",
            action="next",
            safe=True,
            reply_text=reply_text,
            story_id=chosen_story.id,
            story_title=chosen_story.title,
            skill_id=settings.active_skill,
            latency_ms=latency_ms,
        )
        return NextStoryResponse(
            ok=True,
            reply_text=reply_text,
            tts_url=tts_url,
            story=chosen_story,
            wallet=wallet,
        )

    # ---- Device Mission, Wallet & Listening Rules Endpoints ----

    @app.post(
        "/api/device/power_event",
        response_model=PowerEventEntry,
        dependencies=[Depends(verify_device_token)],
    )
    async def device_power_event(body: PowerEventRequest) -> PowerEventEntry:
        entry = storage.record_power_event(
            event=body.event,
            power_mode=body.power_mode,
            reason=body.reason,
            fw_version=body.fw,
            bat_present=body.bat_present,
            bat_pct=body.bat_pct,
            bat_mv=body.bat_mv,
            bat_chg=body.bat_chg,
            bat_ma=body.bat_ma,
            sleep_duration_sec=body.sleep_duration_sec,
            sleep_avg_ma=body.sleep_avg_ma,
        )
        logger.info(
            "Device power_event: event=%s pm=%s reason=%s fw=%s pct=%s mv=%s ma=%s sleep_dur=%ds sleep_ma=%s",
            entry.event,
            entry.power_mode,
            entry.reason or "-",
            body.fw or "-",
            entry.bat_pct,
            entry.bat_mv,
            entry.bat_ma,
            entry.sleep_duration_sec,
            entry.sleep_avg_ma,
        )
        return entry

    @app.get(
        "/api/device/missions/sync",
        response_model=DeviceMissionSyncResponse,
        dependencies=[Depends(verify_device_token)],
    )
    async def device_missions_sync(
        fw: str = Query(default="", max_length=48),
        pm: str = Query(default="", max_length=24),
        bat_present: Optional[str] = Query(default=None),
        bat_pct: Optional[int] = Query(default=None),
        bat_mv: Optional[int] = Query(default=None),
        bat_chg: Optional[str] = Query(default=None),
        bat_full: Optional[str] = Query(default=None),
        bat_usb: Optional[str] = Query(default=None),
        bat_ma: Optional[int] = Query(default=None),
        bat_tte: Optional[int] = Query(default=None),
        bat_ttf: Optional[int] = Query(default=None),
        bat_rem: Optional[int] = Query(default=None),
        bat_fcc: Optional[int] = Query(default=None),
        bat_dc: Optional[int] = Query(default=None),
    ) -> DeviceMissionSyncResponse:
        _record_battery_from_query(
            fw=fw,
            pm=pm,
            bat_present=bat_present,
            bat_pct=bat_pct,
            bat_mv=bat_mv,
            bat_chg=bat_chg,
            bat_full=bat_full,
            bat_usb=bat_usb,
            bat_ma=bat_ma,
            bat_tte=bat_tte,
            bat_ttf=bat_ttf,
            bat_rem=bat_rem,
            bat_fcc=bat_fcc,
            bat_dc=bat_dc,
        )
        return missions.get_device_sync()

    @app.post(
        "/api/device/tasks/start",
        response_model=TaskRun,
        dependencies=[Depends(verify_device_token)],
    )
    async def device_task_start(req: TaskStartRequest) -> TaskRun:
        return missions.start_task(
            req.task_id,
            started_by="device",
            duration_min_override=req.duration_min_override,
        )

    @app.post(
        "/api/device/tasks/{run_id}/finish",
        response_model=TaskRun,
        dependencies=[Depends(verify_device_token)],
    )
    async def device_task_finish(run_id: int) -> TaskRun:
        return missions.finish_task(run_id)

    @app.post(
        "/api/device/tasks/{run_id}/approve",
        dependencies=[Depends(verify_device_token)],
    )
    async def device_task_approve(run_id: int, req: TaskApproveRequest) -> dict[str, Any]:
        run, wallet = missions.approve_task(
            run_id,
            outcome=req.outcome,
            approved_by="device",
            note=req.note,
        )
        return {"ok": True, "run": run.model_dump(), "wallet": wallet.model_dump()}

    @app.post(
        "/api/device/wallet/adjust",
        response_model=WalletSnapshot,
        dependencies=[Depends(verify_device_token)],
    )
    async def device_wallet_adjust(req: WalletAdjustRequest) -> WalletSnapshot:
        return missions.adjust_wallet(
            delta=req.delta,
            actor="parent_device",
            note=req.note,
        )

    @app.post(
        "/api/device/listening/commit",
        response_model=ListeningCommitResponse,
        dependencies=[Depends(verify_device_token)],
    )
    async def device_listening_commit(req: ListeningCommitRequest) -> ListeningCommitResponse:
        return missions.commit_listening_turn(
            story_id=_real_story_id(req.story_id),
            story_title=req.story_title,
            reason=req.reason,
        )

    @app.post(
        "/api/device/listening/complete",
        response_model=ListeningCompleteResponse,
        dependencies=[Depends(verify_device_token)],
    )
    async def device_listening_complete(req: ListeningCompleteRequest) -> ListeningCompleteResponse:
        return missions.complete_story_listening(
            story_id=_real_story_id(req.story_id),
            story_title=req.story_title,
        )

    # ---- Audio & TTS Streaming (Progressive .part + HTTP 206 Range) ----
    # TODO(security): Audio/TTS/OTA GET routes and Parent Web UI are intentionally
    # accessible on the private home LAN without browser login so ESP32 audio streaming
    # and phone management stay zero-friction. Add LAN reverse-proxy auth or Parent PIN
    # if ever exposed beyond the home network.

    @app.get("/api/audio/{story_id}.mp3")
    async def stream_story_audio(story_id: str, request: Request) -> Response:
        final_path, part_path = resolve_safe_media_paths(cfg.audio_cache_dir, story_id, ".mp3")
        active_job = yt.get_active_job(story_id) if hasattr(yt, "get_active_job") else None
        return build_progressive_response(
            request,
            final_path,
            part_path,
            job=active_job,
            media_type="audio/mpeg",
        )

    @app.get("/api/story/pending/{pending_id}.mp3")
    async def stream_pending_story(pending_id: str, request: Request) -> Response:
        """Story audio for a cache miss answered with a filler line: waits (bounded) for the
        background resolve, then streams progressively; plays the not-found line if none."""
        if not SAFE_ID_RE.match(pending_id) or not hasattr(yt, "get_pending"):
            raise HTTPException(status_code=404, detail="Unknown pending story")
        task = yt.get_pending(pending_id)
        if task is None:
            raise HTTPException(status_code=404, detail="Unknown pending story")
        try:
            story = await asyncio.wait_for(asyncio.shield(task), timeout=10.0)
        except asyncio.TimeoutError:
            # Device retries the range request; each retry waits again.
            return Response(status_code=503, headers={"Retry-After": "1"})
        if story is None:
            try:
                _, path = await tts.synthesize(STANDARD_ACTION_REPLIES["not_found"])
            except Exception:  # noqa: BLE001
                raise HTTPException(status_code=404, detail="Story not found")
            return build_range_response(request, path, media_type="audio/mpeg")
        final_path, part_path = resolve_safe_media_paths(cfg.audio_cache_dir, story.id, ".mp3")
        active_job = yt.get_active_job(story.id) if hasattr(yt, "get_active_job") else None
        return build_progressive_response(
            request,
            final_path,
            part_path,
            job=active_job,
            media_type="audio/mpeg",
        )

    @app.get("/api/tts/{tts_id}.mp3")
    async def stream_tts_audio(tts_id: str, request: Request) -> Response:
        path = resolve_safe_media_path(cfg.tts_cache_dir, tts_id, ".mp3")
        return build_range_response(request, path, media_type="audio/mpeg")

    # ---- OTA Endpoints ----

    @app.get("/api/ota/latest", response_model=OtaMetadata)
    async def get_ota_latest() -> OtaMetadata:
        return ota_manager.get_latest()

    @app.get("/api/ota/firmware.bin")
    async def download_ota_firmware(request: Request) -> Response:
        path = ota_manager.get_firmware_path()
        return build_range_response(
            request,
            path,
            media_type="application/octet-stream",
            download_filename="firmware.bin",
        )

    # ---- Parent Web UI & Management APIs ----

    @app.get("/")
    async def serve_parent_ui() -> FileResponse:
        index_path = (WEB_DIR / "index.html").resolve()
        if not index_path.is_file():
            raise HTTPException(status_code=404, detail="Parent UI not found")
        return FileResponse(
            str(index_path),
            media_type="text/html; charset=utf-8",
            headers={"Cache-Control": "no-store"},
        )

    @app.get("/static/{asset_name}")
    async def serve_static_asset(asset_name: str) -> FileResponse:
        if asset_name not in STATIC_ALLOWLIST:
            raise HTTPException(status_code=404, detail="Static asset not found")
        rel_path, media_type = STATIC_ALLOWLIST[asset_name]
        candidate = (WEB_DIR / rel_path).resolve()
        if not str(candidate).startswith(str(WEB_DIR) + os.sep) or not candidate.is_file():
            raise HTTPException(status_code=404, detail="Static asset not found")
        return FileResponse(
            str(candidate),
            media_type=media_type,
            headers={"Cache-Control": "no-cache"},
        )

    @app.get("/api/parent/device/battery", response_model=DeviceBatteryResponse)
    async def parent_get_device_battery(
        limit: int = Query(default=48, ge=1, le=288),
    ) -> DeviceBatteryResponse:
        return DeviceBatteryResponse(
            current=storage.get_latest_battery(),
            history=storage.list_battery_history(limit=limit),
            power_events=storage.list_power_events(limit=12),
        )

    @app.get("/api/parent/skills")
    async def parent_list_skills() -> dict[str, Any]:
        return {"skills": registry.list_skills()}

    @app.get("/api/parent/settings", response_model=ParentSettings)
    async def parent_get_settings() -> ParentSettings:
        return storage.get_settings()

    @app.post("/api/parent/settings", response_model=ParentSettings)
    async def parent_update_settings(patch: ParentSettingsUpdate) -> ParentSettings:
        if patch.active_skill is not None:
            valid_ids = {s["id"] for s in registry.list_skills()}
            if patch.active_skill not in valid_ids:
                raise HTTPException(status_code=400, detail="Unknown active_skill")
        try:
            updated = storage.update_settings(patch)
        except ValidationError as exc:
            raise HTTPException(status_code=400, detail=str(exc.errors()[0].get("msg", "Invalid settings")))
        if patch.max_episodes_per_series is not None and updated.max_episodes_per_series > 0:
            _enforce_series_cap_impl(updated.max_episodes_per_series)
        return updated

    @app.get("/api/parent/history", response_model=list[HistoryEntry])
    async def parent_list_history(limit: int = Query(default=50, ge=1, le=200)) -> list[HistoryEntry]:
        return storage.list_history(limit=limit)

    # ---- Parent Mission, Wallet & Chore Management APIs ----

    @app.get("/api/parent/missions/overview", response_model=ParentMissionOverviewResponse)
    async def parent_missions_overview(
        days: int = Query(default=7, ge=1, le=30),
    ) -> ParentMissionOverviewResponse:
        return missions.get_parent_overview(days=days)

    @app.get("/api/parent/missions/history", response_model=list[DailySummaryItem])
    async def parent_missions_history(
        days: int = Query(default=7, ge=1, le=30),
    ) -> list[DailySummaryItem]:
        return missions.get_daily_summaries(days=days)

    @app.get("/api/parent/tasks", response_model=list[TaskDefinition])
    async def parent_list_tasks() -> list[TaskDefinition]:
        return missions.list_tasks()

    @app.post("/api/parent/tasks/start", response_model=TaskRun)
    async def parent_start_task(req: TaskStartRequest) -> TaskRun:
        return missions.start_task(
            req.task_id,
            started_by="web",
            duration_min_override=req.duration_min_override,
        )

    @app.post("/api/parent/tasks/{task_id}", response_model=TaskDefinition)
    async def parent_update_task(task_id: str, patch: TaskDefinitionUpdate) -> TaskDefinition:
        return missions.update_task(task_id, patch)

    @app.post("/api/parent/tasks/{run_id}/finish", response_model=TaskRun)
    async def parent_finish_task(run_id: int) -> TaskRun:
        return missions.finish_task(run_id)

    @app.post("/api/parent/tasks/{run_id}/approve")
    async def parent_approve_task(run_id: int, req: TaskApproveRequest) -> dict[str, Any]:
        run, wallet = missions.approve_task(
            run_id,
            outcome=req.outcome,
            approved_by="web",
            note=req.note,
        )
        return {"ok": True, "run": run.model_dump(), "wallet": wallet.model_dump()}

    @app.post("/api/parent/wallet/adjust", response_model=WalletSnapshot)
    async def parent_adjust_wallet(req: WalletAdjustRequest) -> WalletSnapshot:
        return missions.adjust_wallet(
            delta=req.delta,
            actor="parent_web",
            note=req.note,
        )

    @app.post("/api/parent/onboarding/reset", response_model=WalletSnapshot)
    async def parent_reset_onboarding(refill: bool = Query(default=False)) -> WalletSnapshot:
        return missions.reset_onboarding(refill_start_carrots=refill)

    @app.get("/api/parent/stories", response_model=list[CachedStoryItem])
    async def parent_list_stories() -> list[CachedStoryItem]:
        return storage.list_stories()

    def _delete_cached_story_impl(story_id: str) -> dict[str, Any]:
        if not SAFE_ID_RE.match(story_id):
            raise HTTPException(status_code=400, detail="Invalid story id")
        if hasattr(yt, "cancel_job"):
            yt.cancel_job(story_id)
        removed = storage.delete_story(story_id)
        if not removed:
            raise HTTPException(status_code=404, detail="Story not found")

        _unlink_story_files(story_id)
        return {"ok": True, "deleted_id": story_id}

    @app.post("/api/parent/stories/enforce-series-cap", response_model=SeriesCapPruneResponse)
    async def parent_enforce_series_cap() -> SeriesCapPruneResponse:
        return _enforce_series_cap_impl()

    @app.post("/api/parent/stories/{story_id}/delete")
    async def parent_delete_story_post(story_id: str) -> dict[str, Any]:
        return _delete_cached_story_impl(story_id)

    @app.delete("/api/parent/stories/{story_id}")
    async def parent_delete_story_delete(story_id: str) -> dict[str, Any]:
        return _delete_cached_story_impl(story_id)

    @app.post("/api/parent/ota/upload", response_model=OtaMetadata)
    async def parent_upload_ota(
        file: UploadFile = File(...),
        version: str = Form(...),
        notes: str = Form(default=""),
    ) -> OtaMetadata:
        # TODO(security): Malware scanning is skipped for self-compiled ESP32 firmware binaries
        # uploaded on the private LAN. Verify firmware provenance before flashing.
        content = await file.read(cfg.max_ota_bytes + 1)
        return ota_manager.save_firmware(
            filename=file.filename or "",
            content=content,
            version=version,
            notes=notes,
        )

    return app


app = create_app()
