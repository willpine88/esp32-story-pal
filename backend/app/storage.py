"""SQLite storage layer for Story Backend."""

from __future__ import annotations

import json
import sqlite3
import threading
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Optional

from .models import (
    BatteryHistoryPoint,
    BatteryTelemetry,
    CachedStoryItem,
    HistoryEntry,
    ParentSettings,
    ParentSettingsUpdate,
)

DEFAULT_VAD_SILENCE_MS = 950
BATTERY_HISTORY_MAX_ROWS = 288
BATTERY_HISTORY_INTERVAL_SEC = 300.0
BATTERY_HISTORY_DELTA_INTERVAL_SEC = 60.0


def utc_now_iso() -> str:
    return datetime.now(timezone.utc).replace(microsecond=0).isoformat()


class Storage:
    """Thread-safe SQLite repository using strictly parameterized queries."""

    def __init__(self, db_path: Path) -> None:
        self.db_path = db_path
        self.db_path.parent.mkdir(parents=True, exist_ok=True)
        self._lock = threading.Lock()
        self._conn = sqlite3.connect(str(self.db_path), check_same_thread=False)
        self._conn.row_factory = sqlite3.Row
        self._init_schema()

    def _init_schema(self) -> None:
        with self._lock:
            cur = self._conn.cursor()
            cur.execute("PRAGMA journal_mode=WAL;")
            cur.execute("PRAGMA foreign_keys=ON;")
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS settings (
                    key TEXT PRIMARY KEY,
                    value TEXT NOT NULL,
                    updated_at TEXT NOT NULL
                )
                """
            )
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS stories (
                    id TEXT PRIMARY KEY,
                    youtube_id TEXT NOT NULL DEFAULT '',
                    title TEXT NOT NULL,
                    channel TEXT NOT NULL DEFAULT '',
                    duration_sec INTEGER NOT NULL DEFAULT 0,
                    query_hint TEXT NOT NULL DEFAULT '',
                    file_path TEXT NOT NULL,
                    size_bytes INTEGER NOT NULL DEFAULT 0,
                    created_at TEXT NOT NULL,
                    last_played_at TEXT,
                    play_count INTEGER NOT NULL DEFAULT 0
                )
                """
            )
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS history (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    created_at TEXT NOT NULL,
                    transcript TEXT NOT NULL DEFAULT '',
                    action TEXT NOT NULL,
                    safe INTEGER NOT NULL,
                    reply_text TEXT NOT NULL DEFAULT '',
                    story_id TEXT,
                    story_title TEXT,
                    skill_id TEXT NOT NULL DEFAULT 'fairy_tale',
                    latency_ms INTEGER NOT NULL DEFAULT 0
                )
                """
            )
            cur.execute(
                "CREATE INDEX IF NOT EXISTS idx_history_created ON history(created_at DESC)"
            )
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS wallet_state (
                    id INTEGER PRIMARY KEY CHECK (id = 1),
                    carrots INTEGER NOT NULL DEFAULT 5,
                    stars INTEGER NOT NULL DEFAULT 0,
                    onboarding_started_date TEXT NOT NULL,
                    updated_at TEXT NOT NULL
                )
                """
            )
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS task_definitions (
                    id TEXT PRIMARY KEY,
                    name TEXT NOT NULL,
                    icon TEXT NOT NULL DEFAULT 'star',
                    duration_min INTEGER NOT NULL DEFAULT 10,
                    reward_carrots INTEGER NOT NULL DEFAULT 1,
                    penalty_carrots INTEGER NOT NULL DEFAULT 1,
                    use_night_slot INTEGER NOT NULL DEFAULT 0,
                    tip TEXT NOT NULL DEFAULT '',
                    enabled INTEGER NOT NULL DEFAULT 1,
                    sort_order INTEGER NOT NULL DEFAULT 0,
                    current_streak INTEGER NOT NULL DEFAULT 0,
                    last_good_date TEXT
                )
                """
            )
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS task_runs (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    task_id TEXT NOT NULL,
                    task_name TEXT NOT NULL,
                    task_icon TEXT NOT NULL DEFAULT 'star',
                    duration_sec INTEGER NOT NULL,
                    reward_carrots INTEGER NOT NULL DEFAULT 1,
                    penalty_carrots INTEGER NOT NULL DEFAULT 1,
                    status TEXT NOT NULL,
                    started_at TEXT NOT NULL,
                    ends_at TEXT NOT NULL,
                    finished_at TEXT,
                    approved_at TEXT,
                    approved_by TEXT,
                    started_by TEXT NOT NULL DEFAULT 'web',
                    note TEXT NOT NULL DEFAULT '',
                    carrots_delta INTEGER NOT NULL DEFAULT 0,
                    streak_bonus INTEGER NOT NULL DEFAULT 0,
                    local_date TEXT NOT NULL
                )
                """
            )
            cur.execute(
                "CREATE INDEX IF NOT EXISTS idx_task_runs_status ON task_runs(status, id DESC)"
            )
            cur.execute(
                "CREATE INDEX IF NOT EXISTS idx_task_runs_date ON task_runs(local_date DESC, id DESC)"
            )
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS wallet_ledger (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    created_at TEXT NOT NULL,
                    local_date TEXT NOT NULL,
                    kind TEXT NOT NULL,
                    carrots_delta INTEGER NOT NULL DEFAULT 0,
                    stars_delta INTEGER NOT NULL DEFAULT 0,
                    carrots_after INTEGER NOT NULL,
                    stars_after INTEGER NOT NULL,
                    ref_task_run_id INTEGER,
                    story_id TEXT,
                    story_title TEXT,
                    actor TEXT NOT NULL DEFAULT 'system',
                    note TEXT NOT NULL DEFAULT ''
                )
                """
            )
            cur.execute(
                "CREATE INDEX IF NOT EXISTS idx_wallet_ledger_date ON wallet_ledger(local_date DESC, id DESC)"
            )
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS daily_counters (
                    local_date TEXT PRIMARY KEY,
                    turns_used INTEGER NOT NULL DEFAULT 0,
                    carrots_deducted INTEGER NOT NULL DEFAULT 0,
                    stories_completed INTEGER NOT NULL DEFAULT 0
                )
                """
            )
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS device_telemetry (
                    id INTEGER PRIMARY KEY CHECK (id = 1),
                    fw_version TEXT NOT NULL DEFAULT '',
                    mode TEXT NOT NULL DEFAULT '',
                    present INTEGER NOT NULL DEFAULT 0,
                    percent INTEGER,
                    voltage_mv INTEGER,
                    charging INTEGER NOT NULL DEFAULT 0,
                    charge_done INTEGER NOT NULL DEFAULT 0,
                    usb_present INTEGER NOT NULL DEFAULT 0,
                    current_ma INTEGER,
                    time_to_empty_min INTEGER,
                    time_to_full_min INTEGER,
                    updated_at TEXT NOT NULL
                )
                """
            )
            cur.execute(
                """
                CREATE TABLE IF NOT EXISTS battery_history (
                    id INTEGER PRIMARY KEY AUTOINCREMENT,
                    recorded_at TEXT NOT NULL,
                    present INTEGER NOT NULL DEFAULT 0,
                    percent INTEGER,
                    voltage_mv INTEGER,
                    charging INTEGER NOT NULL DEFAULT 0,
                    charge_done INTEGER NOT NULL DEFAULT 0,
                    usb_present INTEGER NOT NULL DEFAULT 0,
                    current_ma INTEGER
                )
                """
            )
            cur.execute(
                "CREATE INDEX IF NOT EXISTS idx_battery_history_id ON battery_history(id DESC)"
            )
            self._conn.commit()

    def close(self) -> None:
        with self._lock:
            self._conn.close()

    # ---- Parent Settings ----

    def get_settings(self) -> ParentSettings:
        with self._lock:
            row = self._conn.execute(
                "SELECT value FROM settings WHERE key = ?", ("parent_settings",)
            ).fetchone()
        if not row:
            return ParentSettings(vad_silence_ms=DEFAULT_VAD_SILENCE_MS)
        try:
            data = json.loads(row["value"])
            return ParentSettings.model_validate(data)
        except Exception:
            return ParentSettings(vad_silence_ms=DEFAULT_VAD_SILENCE_MS)

    def update_settings(self, patch: ParentSettingsUpdate) -> ParentSettings:
        current = self.get_settings().model_dump()
        updates = patch.model_dump(exclude_none=True)
        for key, value in updates.items():
            if key in ("allowed_channels", "blocked_keywords") and isinstance(value, list):
                cleaned: list[str] = []
                seen: set[str] = set()
                for item in value:
                    text = str(item).strip()
                    if text and text.lower() not in seen:
                        cleaned.append(text)
                        seen.add(text.lower())
                current[key] = cleaned
            else:
                current[key] = value
        validated = ParentSettings.model_validate(current)
        payload = json.dumps(validated.model_dump(), ensure_ascii=False)
        now = utc_now_iso()
        with self._lock:
            self._conn.execute(
                """
                INSERT INTO settings (key, value, updated_at)
                VALUES (?, ?, ?)
                ON CONFLICT(key) DO UPDATE SET value = excluded.value, updated_at = excluded.updated_at
                """,
                ("parent_settings", payload, now),
            )
            self._conn.commit()
        return validated

    # ---- Stories Cache ----

    def upsert_story(
        self,
        *,
        story_id: str,
        youtube_id: str,
        title: str,
        channel: str,
        duration_sec: int,
        query_hint: str,
        file_path: str,
        size_bytes: int,
        mark_played: bool = True,
    ) -> CachedStoryItem:
        now = utc_now_iso()
        initial_last_played = now if mark_played else None
        initial_play_count = 1 if mark_played else 0
        with self._lock:
            if mark_played:
                conflict_play_sql = """
                    last_played_at = excluded.last_played_at,
                    play_count = stories.play_count + 1
                """
            else:
                conflict_play_sql = """
                    last_played_at = stories.last_played_at,
                    play_count = stories.play_count
                """
            self._conn.execute(
                f"""
                INSERT INTO stories (
                    id, youtube_id, title, channel, duration_sec, query_hint,
                    file_path, size_bytes, created_at, last_played_at, play_count
                )
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(id) DO UPDATE SET
                    title = excluded.title,
                    channel = excluded.channel,
                    duration_sec = excluded.duration_sec,
                    query_hint = CASE
                        WHEN instr(lower(stories.query_hint), lower(excluded.query_hint)) > 0
                            THEN stories.query_hint
                        WHEN stories.query_hint = ''
                            THEN excluded.query_hint
                        ELSE stories.query_hint || ' | ' || excluded.query_hint
                    END,
                    file_path = excluded.file_path,
                    size_bytes = excluded.size_bytes,
                    {conflict_play_sql}
                """,
                (
                    story_id,
                    youtube_id,
                    title,
                    channel,
                    int(duration_sec),
                    query_hint,
                    file_path,
                    int(size_bytes),
                    now,
                    initial_last_played,
                    initial_play_count,
                ),
            )
            self._conn.commit()
            row = self._conn.execute(
                "SELECT * FROM stories WHERE id = ?", (story_id,)
            ).fetchone()
        return self._row_to_story(row)

    def mark_story_played(self, story_id: str) -> Optional[CachedStoryItem]:
        now = utc_now_iso()
        with self._lock:
            self._conn.execute(
                """
                UPDATE stories
                SET last_played_at = ?, play_count = play_count + 1
                WHERE id = ?
                """,
                (now, story_id),
            )
            self._conn.commit()
            row = self._conn.execute(
                "SELECT * FROM stories WHERE id = ?", (story_id,)
            ).fetchone()
        return self._row_to_story(row) if row else None

    def update_story_size(self, story_id: str, size_bytes: int, file_path: Optional[str] = None) -> None:
        with self._lock:
            if file_path is not None:
                self._conn.execute(
                    "UPDATE stories SET size_bytes = ?, file_path = ? WHERE id = ?",
                    (int(size_bytes), file_path, story_id),
                )
            else:
                self._conn.execute(
                    "UPDATE stories SET size_bytes = ? WHERE id = ?",
                    (int(size_bytes), story_id),
                )
            self._conn.commit()

    def get_story(self, story_id: str) -> Optional[CachedStoryItem]:
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM stories WHERE id = ?", (story_id,)
            ).fetchone()
        return self._row_to_story(row) if row else None

    def list_stories(self) -> list[CachedStoryItem]:
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM stories ORDER BY COALESCE(last_played_at, created_at) DESC"
            ).fetchall()
        return [self._row_to_story(r) for r in rows]

    def count_stories(self) -> int:
        with self._lock:
            row = self._conn.execute("SELECT COUNT(*) AS cnt FROM stories").fetchone()
        return int(row["cnt"]) if row else 0

    def delete_story(self, story_id: str) -> Optional[dict[str, Any]]:
        with self._lock:
            row = self._conn.execute(
                "SELECT id, file_path FROM stories WHERE id = ?", (story_id,)
            ).fetchone()
            if not row:
                return None
            self._conn.execute("DELETE FROM stories WHERE id = ?", (story_id,))
            self._conn.commit()
        return {"id": row["id"], "file_path": row["file_path"]}

    # ---- History ----

    def add_history(
        self,
        *,
        transcript: str,
        action: str,
        safe: bool,
        reply_text: str,
        story_id: Optional[str] = None,
        story_title: Optional[str] = None,
        skill_id: str = "fairy_tale",
        latency_ms: int = 0,
    ) -> HistoryEntry:
        now = utc_now_iso()
        with self._lock:
            cur = self._conn.execute(
                """
                INSERT INTO history (
                    created_at, transcript, action, safe, reply_text,
                    story_id, story_title, skill_id, latency_ms
                )
                VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
                """,
                (
                    now,
                    transcript,
                    action,
                    1 if safe else 0,
                    reply_text,
                    story_id,
                    story_title,
                    skill_id,
                    int(latency_ms),
                ),
            )
            self._conn.commit()
            row_id = int(cur.lastrowid)
            row = self._conn.execute(
                "SELECT * FROM history WHERE id = ?", (row_id,)
            ).fetchone()
        return self._row_to_history(row)

    def list_history(self, limit: int = 50) -> list[HistoryEntry]:
        safe_limit = max(1, min(int(limit), 200))
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM history ORDER BY id DESC LIMIT ?", (safe_limit,)
            ).fetchall()
        return [self._row_to_history(r) for r in rows]

    def list_recent_played_stories(self, limit: int = 20) -> list[tuple[str, str]]:
        """Return most recently played (story_id, story_title) pairs, newest first."""
        safe_limit = max(1, min(int(limit), 200))
        with self._lock:
            rows = self._conn.execute(
                """
                SELECT story_id, COALESCE(story_title, '') AS story_title
                FROM history
                WHERE story_id IS NOT NULL AND story_id != ''
                ORDER BY id DESC
                LIMIT ?
                """,
                (safe_limit,),
            ).fetchall()
        return [(str(r["story_id"]), str(r["story_title"])) for r in rows]

    # ---- Device Battery Telemetry & Bounded History ----

    def record_battery_telemetry(
        self,
        *,
        present: bool,
        percent: Optional[int] = None,
        voltage_mv: Optional[int] = None,
        charging: bool = False,
        charge_done: bool = False,
        usb_present: bool = False,
        current_ma: Optional[int] = None,
        time_to_empty_min: Optional[int] = None,
        time_to_full_min: Optional[int] = None,
        fw_version: str = "",
        mode: str = "",
    ) -> tuple[BatteryTelemetry, bool]:
        """Persist latest device battery telemetry and append a throttled history point.

        Returns (latest_telemetry, history_appended).
        """
        now_dt = datetime.now(timezone.utc).replace(microsecond=0)
        now = now_dt.isoformat()
        clean_pct = max(0, min(100, int(percent))) if (present and percent is not None) else None
        clean_mv = int(voltage_mv) if (voltage_mv is not None and voltage_mv >= 0) else None
        clean_ma = int(current_ma) if current_ma is not None else None
        clean_tte = int(time_to_empty_min) if (time_to_empty_min is not None and time_to_empty_min >= 0) else None
        clean_ttf = int(time_to_full_min) if (time_to_full_min is not None and time_to_full_min >= 0) else None

        history_appended = False
        with self._lock:
            prev_row = self._conn.execute(
                "SELECT fw_version, mode FROM device_telemetry WHERE id = 1"
            ).fetchone()
            eff_fw = fw_version.strip() or (str(prev_row["fw_version"]) if prev_row else "")
            eff_mode = mode.strip() or (str(prev_row["mode"]) if prev_row else "")

            self._conn.execute(
                """
                INSERT INTO device_telemetry (
                    id, fw_version, mode, present, percent, voltage_mv,
                    charging, charge_done, usb_present, current_ma,
                    time_to_empty_min, time_to_full_min, updated_at
                )
                VALUES (1, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
                ON CONFLICT(id) DO UPDATE SET
                    fw_version = excluded.fw_version,
                    mode = excluded.mode,
                    present = excluded.present,
                    percent = excluded.percent,
                    voltage_mv = excluded.voltage_mv,
                    charging = excluded.charging,
                    charge_done = excluded.charge_done,
                    usb_present = excluded.usb_present,
                    current_ma = excluded.current_ma,
                    time_to_empty_min = excluded.time_to_empty_min,
                    time_to_full_min = excluded.time_to_full_min,
                    updated_at = excluded.updated_at
                """,
                (
                    eff_fw[:48],
                    eff_mode[:24],
                    1 if present else 0,
                    clean_pct,
                    clean_mv,
                    1 if charging else 0,
                    1 if charge_done else 0,
                    1 if usb_present else 0,
                    clean_ma,
                    clean_tte,
                    clean_ttf,
                    now,
                ),
            )

            last_hist = self._conn.execute(
                "SELECT * FROM battery_history ORDER BY id DESC LIMIT 1"
            ).fetchone()
            should_append = False
            if last_hist is None:
                should_append = True
            else:
                state_changed = (
                    bool(last_hist["present"]) != present
                    or bool(last_hist["charging"]) != charging
                    or bool(last_hist["charge_done"]) != charge_done
                    or bool(last_hist["usb_present"]) != usb_present
                )
                try:
                    last_dt = datetime.fromisoformat(str(last_hist["recorded_at"]))
                    age_sec = max(0.0, (now_dt - last_dt).total_seconds())
                except ValueError:
                    age_sec = BATTERY_HISTORY_INTERVAL_SEC + 1.0
                pct_delta = (
                    abs(int(last_hist["percent"]) - clean_pct)
                    if (last_hist["percent"] is not None and clean_pct is not None)
                    else 0
                )
                if state_changed or age_sec >= BATTERY_HISTORY_INTERVAL_SEC:
                    should_append = True
                elif pct_delta >= 2 and age_sec >= BATTERY_HISTORY_DELTA_INTERVAL_SEC:
                    should_append = True

            if should_append:
                self._conn.execute(
                    """
                    INSERT INTO battery_history (
                        recorded_at, present, percent, voltage_mv,
                        charging, charge_done, usb_present, current_ma
                    )
                    VALUES (?, ?, ?, ?, ?, ?, ?, ?)
                    """,
                    (
                        now,
                        1 if present else 0,
                        clean_pct,
                        clean_mv,
                        1 if charging else 0,
                        1 if charge_done else 0,
                        1 if usb_present else 0,
                        clean_ma,
                    ),
                )
                self._conn.execute(
                    """
                    DELETE FROM battery_history
                    WHERE id NOT IN (
                        SELECT id FROM battery_history ORDER BY id DESC LIMIT ?
                    )
                    """,
                    (BATTERY_HISTORY_MAX_ROWS,),
                )
                history_appended = True

            self._conn.commit()
            row = self._conn.execute(
                "SELECT * FROM device_telemetry WHERE id = 1"
            ).fetchone()
        return self._row_to_battery(row), history_appended

    def get_latest_battery(self) -> Optional[BatteryTelemetry]:
        with self._lock:
            row = self._conn.execute(
                "SELECT * FROM device_telemetry WHERE id = 1"
            ).fetchone()
        if not row:
            return None
        return self._row_to_battery(row)

    def list_battery_history(self, limit: int = 48) -> list[BatteryHistoryPoint]:
        safe_limit = max(1, min(int(limit), BATTERY_HISTORY_MAX_ROWS))
        with self._lock:
            rows = self._conn.execute(
                "SELECT * FROM battery_history ORDER BY id DESC LIMIT ?", (safe_limit,)
            ).fetchall()
        # Chronological order (oldest -> newest) for charts/sparklines
        return [
            BatteryHistoryPoint(
                recorded_at=str(r["recorded_at"]),
                present=bool(r["present"]),
                percent=int(r["percent"]) if r["percent"] is not None else None,
                voltage_mv=int(r["voltage_mv"]) if r["voltage_mv"] is not None else None,
                charging=bool(r["charging"]),
                charge_done=bool(r["charge_done"]),
                usb_present=bool(r["usb_present"]),
                current_ma=int(r["current_ma"]) if r["current_ma"] is not None else None,
            )
            for r in reversed(rows)
        ]

    @staticmethod
    def _row_to_battery(row: sqlite3.Row) -> BatteryTelemetry:
        return BatteryTelemetry(
            present=bool(row["present"]),
            percent=int(row["percent"]) if row["percent"] is not None else None,
            voltage_mv=int(row["voltage_mv"]) if row["voltage_mv"] is not None else None,
            charging=bool(row["charging"]),
            charge_done=bool(row["charge_done"]),
            usb_present=bool(row["usb_present"]),
            current_ma=int(row["current_ma"]) if row["current_ma"] is not None else None,
            time_to_empty_min=int(row["time_to_empty_min"]) if row["time_to_empty_min"] is not None else None,
            time_to_full_min=int(row["time_to_full_min"]) if row["time_to_full_min"] is not None else None,
            fw_version=str(row["fw_version"] or ""),
            mode=str(row["mode"] or ""),
            updated_at=str(row["updated_at"] or ""),
        )

    @staticmethod
    def _row_to_story(row: sqlite3.Row) -> CachedStoryItem:
        return CachedStoryItem(
            id=row["id"],
            youtube_id=row["youtube_id"],
            title=row["title"],
            channel=row["channel"],
            duration_sec=int(row["duration_sec"]),
            query_hint=row["query_hint"],
            size_bytes=int(row["size_bytes"]),
            audio_url=f"/api/audio/{row['id']}.mp3",
            created_at=row["created_at"],
            last_played_at=row["last_played_at"],
            play_count=int(row["play_count"]),
        )

    @staticmethod
    def _row_to_history(row: sqlite3.Row) -> HistoryEntry:
        return HistoryEntry(
            id=int(row["id"]),
            created_at=row["created_at"],
            transcript=row["transcript"],
            action=row["action"],
            safe=bool(row["safe"]),
            reply_text=row["reply_text"],
            story_id=row["story_id"],
            story_title=row["story_title"],
            skill_id=row["skill_id"],
            latency_ms=int(row["latency_ms"]),
        )
