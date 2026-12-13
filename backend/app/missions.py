"""Mission, carrot wallet, star rewards, streaks, and daily caps service."""

from __future__ import annotations

import sqlite3
from datetime import date, datetime, timedelta, timezone
from typing import Callable, Optional

from fastapi import HTTPException

from .models import (
    ApprovalOutcome,
    DailySummaryItem,
    DeviceMissionSyncResponse,
    LedgerEntry,
    ListeningCommitResponse,
    ListeningCompleteResponse,
    MissionRules,
    ParentMissionOverviewResponse,
    ParentSettings,
    TASK_ID_RE,
    TaskDefinition,
    TaskDefinitionUpdate,
    TaskRun,
    WalletSnapshot,
    _hhmm_to_minutes,
)
from .storage import Storage

DEFAULT_TASKS: tuple[dict[str, object], ...] = (
    {
        "id": "eat",
        "name": "Ăn cơm",
        "icon": "eat",
        "duration_min": 30,
        "reward_carrots": 1,
        "penalty_carrots": 1,
        "use_night_slot": 0,
        "tip": "Ngồi ăn ngoan, tự xúc (không cần ép ăn hết)",
        "enabled": 1,
        "sort_order": 1,
    },
    {
        "id": "brush",
        "name": "Đánh răng",
        "icon": "brush",
        "duration_min": 2,
        "reward_carrots": 1,
        "penalty_carrots": 0,
        "use_night_slot": 0,
        "tip": "Đánh đều các mặt răng trong 2 phút theo nhịp",
        "enabled": 1,
        "sort_order": 2,
    },
    {
        "id": "tidy",
        "name": "Dọn đồ chơi",
        "icon": "tidy",
        "duration_min": 10,
        "reward_carrots": 1,
        "penalty_carrots": 1,
        "use_night_slot": 0,
        "tip": "Cất đồ chơi gọn gàng về đúng chỗ sau khi chơi",
        "enabled": 1,
        "sort_order": 3,
    },
    {
        "id": "bedtime",
        "name": "Đi ngủ đúng giờ",
        "icon": "bedtime",
        "duration_min": 15,
        "reward_carrots": 1,
        "penalty_carrots": 1,
        "use_night_slot": 1,
        "tip": "Lên giường đúng giờ ngủ đêm (bố mẹ duyệt sáng hôm sau)",
        "enabled": 1,
        "sort_order": 4,
    },
)


def _utc_now() -> datetime:
    return datetime.now(timezone.utc).replace(microsecond=0)


def _parse_iso(ts: Optional[str]) -> Optional[datetime]:
    if not ts:
        return None
    try:
        dt = datetime.fromisoformat(ts)
        if dt.tzinfo is None:
            dt = dt.replace(tzinfo=timezone.utc)
        return dt.astimezone(timezone.utc)
    except ValueError:
        return None


class MissionService:
    """Source of truth for Bé Thỏ's carrot wallet, chores, streaks, and listening limits."""

    def __init__(
        self,
        storage: Storage,
        *,
        tz_offset_hours: int = 7,
        clock: Optional[Callable[[], datetime]] = None,
    ) -> None:
        self.storage = storage
        self._tz = timezone(timedelta(hours=tz_offset_hours))
        self._clock = clock or _utc_now
        self._ensure_seeded()

    def _now_utc(self) -> datetime:
        dt = self._clock()
        if dt.tzinfo is None:
            return dt.replace(tzinfo=timezone.utc)
        return dt.astimezone(timezone.utc).replace(microsecond=0)

    def _now_local(self) -> datetime:
        return self._now_utc().astimezone(self._tz)

    def _today_str(self) -> str:
        return self._now_local().date().isoformat()

    def _ensure_seeded(self) -> None:
        settings = self.storage.get_settings()
        now_iso = self._now_utc().isoformat()
        today = self._today_str()
        with self.storage._lock:
            conn = self.storage._conn
            row = conn.execute("SELECT id FROM wallet_state WHERE id = 1").fetchone()
            if not row:
                start_carrots = max(0, int(settings.onboarding_start_carrots))
                conn.execute(
                    """
                    INSERT INTO wallet_state (id, carrots, stars, onboarding_started_date, updated_at)
                    VALUES (1, ?, 0, ?, ?)
                    """,
                    (start_carrots, today, now_iso),
                )
                conn.execute(
                    """
                    INSERT INTO wallet_ledger (
                        created_at, local_date, kind, carrots_delta, stars_delta,
                        carrots_after, stars_after, actor, note
                    )
                    VALUES (?, ?, 'onboarding_init', ?, 0, ?, 0, 'system', ?)
                    """,
                    (
                        now_iso,
                        today,
                        start_carrots,
                        start_carrots,
                        "Tặng cà rốt khởi đầu tuần làm quen",
                    ),
                )

            cnt_row = conn.execute("SELECT COUNT(*) AS cnt FROM task_definitions").fetchone()
            if not cnt_row or int(cnt_row["cnt"]) == 0:
                for task in DEFAULT_TASKS:
                    conn.execute(
                        """
                        INSERT INTO task_definitions (
                            id, name, icon, duration_min, reward_carrots, penalty_carrots,
                            use_night_slot, tip, enabled, sort_order, current_streak, last_good_date
                        )
                        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0, NULL)
                        """,
                        (
                            task["id"],
                            task["name"],
                            task["icon"],
                            task["duration_min"],
                            task["reward_carrots"],
                            task["penalty_carrots"],
                            task["use_night_slot"],
                            task["tip"],
                            task["enabled"],
                            task["sort_order"],
                        ),
                    )
            conn.commit()

    def _get_daily_locked(self, local_date: str) -> tuple[int, int, int]:
        row = self.storage._conn.execute(
            "SELECT turns_used, carrots_deducted, stories_completed FROM daily_counters WHERE local_date = ?",
            (local_date,),
        ).fetchone()
        if not row:
            return 0, 0, 0
        return int(row["turns_used"]), int(row["carrots_deducted"]), int(row["stories_completed"])

    def _upsert_daily_locked(
        self,
        local_date: str,
        *,
        turns_delta: int = 0,
        deducted_delta: int = 0,
        completed_delta: int = 0,
    ) -> None:
        self.storage._conn.execute(
            """
            INSERT INTO daily_counters (local_date, turns_used, carrots_deducted, stories_completed)
            VALUES (?, ?, ?, ?)
            ON CONFLICT(local_date) DO UPDATE SET
                turns_used = daily_counters.turns_used + excluded.turns_used,
                carrots_deducted = daily_counters.carrots_deducted + excluded.carrots_deducted,
                stories_completed = daily_counters.stories_completed + excluded.stories_completed
            """,
            (local_date, int(turns_delta), int(deducted_delta), int(completed_delta)),
        )

    def _insert_ledger_locked(
        self,
        *,
        created_at: str,
        local_date: str,
        kind: str,
        carrots_delta: int,
        stars_delta: int,
        carrots_after: int,
        stars_after: int,
        actor: str,
        note: str = "",
        ref_task_run_id: Optional[int] = None,
        story_id: Optional[str] = None,
        story_title: Optional[str] = None,
    ) -> None:
        self.storage._conn.execute(
            """
            INSERT INTO wallet_ledger (
                created_at, local_date, kind, carrots_delta, stars_delta,
                carrots_after, stars_after, ref_task_run_id, story_id, story_title, actor, note
            )
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
            """,
            (
                created_at,
                local_date,
                kind,
                int(carrots_delta),
                int(stars_delta),
                int(carrots_after),
                int(stars_after),
                ref_task_run_id,
                story_id,
                story_title,
                actor,
                note[:200],
            ),
        )

    def _auto_finish_expired_runs_locked(self, now_utc: datetime) -> None:
        """Move timed-out running tasks to pending_approval (NEVER auto-approves or changes carrots)."""
        rows = self.storage._conn.execute(
            "SELECT id, ends_at FROM task_runs WHERE status = 'running'"
        ).fetchall()
        changed = False
        for row in rows:
            ends_dt = _parse_iso(row["ends_at"])
            if ends_dt is not None and now_utc >= ends_dt:
                self.storage._conn.execute(
                    """
                    UPDATE task_runs
                    SET status = 'pending_approval', finished_at = ?
                    WHERE id = ? AND status = 'running'
                    """,
                    (ends_dt.isoformat(), int(row["id"])),
                )
                changed = True
        if changed:
            self.storage._conn.commit()

    def _compute_onboarding(
        self, started_date_str: str, settings: ParentSettings
    ) -> tuple[bool, int]:
        if settings.onboarding_days <= 0:
            return False, 0
        try:
            start_d = date.fromisoformat(started_date_str)
        except ValueError:
            return False, 0
        today_d = self._now_local().date()
        elapsed = (today_d - start_d).days
        if elapsed < 0:
            return True, settings.onboarding_days
        if elapsed < settings.onboarding_days:
            return True, settings.onboarding_days - elapsed
        return False, 0

    def _build_wallet_locked(self, settings: ParentSettings) -> WalletSnapshot:
        row = self.storage._conn.execute(
            "SELECT carrots, stars, onboarding_started_date FROM wallet_state WHERE id = 1"
        ).fetchone()
        carrots = int(row["carrots"]) if row else int(settings.onboarding_start_carrots)
        stars = int(row["stars"]) if row else 0
        onboarding_started = str(row["onboarding_started_date"]) if row else self._today_str()

        today = self._today_str()
        turns_used, deducted_today, _ = self._get_daily_locked(today)
        onboarding_active, days_left = self._compute_onboarding(onboarding_started, settings)

        blocked_reason: str = ""
        can_listen = True
        if turns_used >= settings.daily_listening_cap:
            can_listen = False
            blocked_reason = "daily_cap"
        elif carrots <= 0:
            can_listen = False
            blocked_reason = "no_carrots"

        return WalletSnapshot(
            carrots=carrots,
            stars=stars,
            stars_per_carrot=settings.stars_per_carrot,
            turns_used_today=turns_used,
            daily_listening_cap=settings.daily_listening_cap,
            carrots_deducted_today=deducted_today,
            max_daily_deduction=settings.max_daily_deduction,
            onboarding_active=onboarding_active,
            onboarding_days_left=days_left,
            onboarding_started_date=onboarding_started,
            can_listen=can_listen,
            listening_blocked_reason=blocked_reason,  # type: ignore[arg-type]
        )

    @staticmethod
    def _build_rules(settings: ParentSettings) -> MissionRules:
        return MissionRules(
            preview_free_sec=settings.preview_free_sec,
            max_previews_per_turn=settings.max_previews_per_turn,
            stars_per_carrot=settings.stars_per_carrot,
            daily_listening_cap=settings.daily_listening_cap,
            max_daily_deduction=settings.max_daily_deduction,
            onboarding_days=settings.onboarding_days,
            streak_bonus_days=settings.streak_bonus_days,
            streak_bonus_carrots=settings.streak_bonus_carrots,
            parent_confirm_hold_ms=settings.parent_confirm_hold_ms,
            screen_rotation=settings.screen_rotation,
            battery_dim_minutes=settings.battery_dim_minutes,
            battery_sleep_minutes=settings.battery_sleep_minutes,
            battery_capacity_mah=settings.battery_capacity_mah,
        )

    @staticmethod
    def _row_to_task(row: sqlite3.Row) -> TaskDefinition:
        return TaskDefinition(
            id=str(row["id"]),
            name=str(row["name"]),
            icon=str(row["icon"]),  # type: ignore[arg-type]
            duration_min=int(row["duration_min"]),
            reward_carrots=int(row["reward_carrots"]),
            penalty_carrots=int(row["penalty_carrots"]),
            use_night_slot=bool(row["use_night_slot"]),
            tip=str(row["tip"]),
            enabled=bool(row["enabled"]),
            sort_order=int(row["sort_order"]),
            current_streak=int(row["current_streak"]),
            last_good_date=row["last_good_date"],
        )

    def _row_to_run(self, row: sqlite3.Row, now_utc: datetime) -> TaskRun:
        status = str(row["status"])
        remaining_sec = 0
        pending_minutes = 0
        if status == "running":
            ends_dt = _parse_iso(row["ends_at"])
            if ends_dt is not None:
                remaining_sec = max(0, int((ends_dt - now_utc).total_seconds()))
        elif status == "pending_approval":
            fin_dt = _parse_iso(row["finished_at"]) or _parse_iso(row["ends_at"])
            if fin_dt is not None:
                pending_minutes = max(0, int((now_utc - fin_dt).total_seconds() // 60))

        return TaskRun(
            id=int(row["id"]),
            task_id=str(row["task_id"]),
            task_name=str(row["task_name"]),
            task_icon=str(row["task_icon"]),  # type: ignore[arg-type]
            duration_sec=int(row["duration_sec"]),
            remaining_sec=remaining_sec,
            reward_carrots=int(row["reward_carrots"]),
            penalty_carrots=int(row["penalty_carrots"]),
            status=status,  # type: ignore[arg-type]
            started_at=str(row["started_at"]),
            ends_at=str(row["ends_at"]),
            finished_at=row["finished_at"],
            approved_at=row["approved_at"],
            approved_by=row["approved_by"],
            started_by=str(row["started_by"]),
            note=str(row["note"]),
            carrots_delta=int(row["carrots_delta"]),
            streak_bonus=int(row["streak_bonus"]),
            local_date=str(row["local_date"]),
            pending_minutes=pending_minutes,
        )

    @staticmethod
    def _row_to_ledger(row: sqlite3.Row) -> LedgerEntry:
        return LedgerEntry(
            id=int(row["id"]),
            created_at=str(row["created_at"]),
            local_date=str(row["local_date"]),
            kind=str(row["kind"]),
            carrots_delta=int(row["carrots_delta"]),
            stars_delta=int(row["stars_delta"]),
            carrots_after=int(row["carrots_after"]),
            stars_after=int(row["stars_after"]),
            ref_task_run_id=row["ref_task_run_id"],
            story_id=row["story_id"],
            story_title=row["story_title"],
            actor=str(row["actor"]),
            note=str(row["note"]),
        )

    # ---- Public APIs ----

    def get_wallet(self) -> WalletSnapshot:
        settings = self.storage.get_settings()
        with self.storage._lock:
            return self._build_wallet_locked(settings)

    def list_tasks(self) -> list[TaskDefinition]:
        with self.storage._lock:
            rows = self.storage._conn.execute(
                "SELECT * FROM task_definitions ORDER BY sort_order ASC, id ASC"
            ).fetchall()
        return [self._row_to_task(r) for r in rows]

    def update_task(self, task_id: str, patch: TaskDefinitionUpdate) -> TaskDefinition:
        clean_id = task_id.strip().lower()
        if not TASK_ID_RE.match(clean_id):
            raise HTTPException(status_code=400, detail="Mã nhiệm vụ không hợp lệ")

        updates = patch.model_dump(exclude_none=True)
        with self.storage._lock:
            row = self.storage._conn.execute(
                "SELECT * FROM task_definitions WHERE id = ?", (clean_id,)
            ).fetchone()
            if not row:
                raise HTTPException(status_code=404, detail="Không tìm thấy nhiệm vụ")

            cur = self._row_to_task(row).model_dump()
            for k, v in updates.items():
                cur[k] = v.strip() if isinstance(v, str) else v

            self.storage._conn.execute(
                """
                UPDATE task_definitions
                SET name = ?, icon = ?, duration_min = ?, reward_carrots = ?,
                    penalty_carrots = ?, use_night_slot = ?, tip = ?, enabled = ?
                WHERE id = ?
                """,
                (
                    cur["name"],
                    cur["icon"],
                    int(cur["duration_min"]),
                    int(cur["reward_carrots"]),
                    int(cur["penalty_carrots"]),
                    1 if cur["use_night_slot"] else 0,
                    cur["tip"],
                    1 if cur["enabled"] else 0,
                    clean_id,
                ),
            )
            self.storage._conn.commit()
            updated = self.storage._conn.execute(
                "SELECT * FROM task_definitions WHERE id = ?", (clean_id,)
            ).fetchone()
        return self._row_to_task(updated)

    def _compute_duration_sec(
        self, task: TaskDefinition, settings: ParentSettings, override_min: Optional[int]
    ) -> int:
        if override_min is not None:
            return max(60, int(override_min) * 60)
        if task.use_night_slot:
            night_min = _hhmm_to_minutes(settings.slot_night_start)
            now_loc = self._now_local()
            night_dt = now_loc.replace(
                hour=night_min // 60, minute=night_min % 60, second=0, microsecond=0
            )
            diff_sec = int((night_dt - now_loc).total_seconds())
            if 60 <= diff_sec <= 4 * 3600:
                return diff_sec
        return max(60, int(task.duration_min or 10) * 60)

    def start_task(
        self,
        task_id: str,
        *,
        started_by: str = "web",
        duration_min_override: Optional[int] = None,
    ) -> TaskRun:
        clean_id = task_id.strip().lower()
        if not TASK_ID_RE.match(clean_id):
            raise HTTPException(status_code=400, detail="Mã nhiệm vụ không hợp lệ")

        settings = self.storage.get_settings()
        now_utc = self._now_utc()
        today = self._today_str()

        with self.storage._lock:
            self._auto_finish_expired_runs_locked(now_utc)
            running = self.storage._conn.execute(
                "SELECT id, task_name FROM task_runs WHERE status = 'running' LIMIT 1"
            ).fetchone()
            if running:
                raise HTTPException(
                    status_code=409,
                    detail=f"Đang có nhiệm vụ '{running['task_name']}' đang chạy, hãy hoàn thành hoặc hủy trước",
                )

            trow = self.storage._conn.execute(
                "SELECT * FROM task_definitions WHERE id = ?", (clean_id,)
            ).fetchone()
            if not trow:
                raise HTTPException(status_code=404, detail="Không tìm thấy nhiệm vụ")
            task = self._row_to_task(trow)
            if not task.enabled:
                raise HTTPException(status_code=400, detail="Nhiệm vụ này đang bị tắt")

            dur_sec = self._compute_duration_sec(task, settings, duration_min_override)
            ends_utc = now_utc + timedelta(seconds=dur_sec)

            cur = self.storage._conn.execute(
                """
                INSERT INTO task_runs (
                    task_id, task_name, task_icon, duration_sec, reward_carrots, penalty_carrots,
                    status, started_at, ends_at, started_by, local_date
                )
                VALUES (?, ?, ?, ?, ?, ?, 'running', ?, ?, ?, ?)
                """,
                (
                    task.id,
                    task.name,
                    task.icon,
                    dur_sec,
                    task.reward_carrots,
                    task.penalty_carrots,
                    now_utc.isoformat(),
                    ends_utc.isoformat(),
                    started_by,
                    today,
                ),
            )
            self.storage._conn.commit()
            run_id = int(cur.lastrowid)
            row = self.storage._conn.execute(
                "SELECT * FROM task_runs WHERE id = ?", (run_id,)
            ).fetchone()
        return self._row_to_run(row, now_utc)

    def finish_task(self, run_id: int) -> TaskRun:
        now_utc = self._now_utc()
        with self.storage._lock:
            self._auto_finish_expired_runs_locked(now_utc)
            row = self.storage._conn.execute(
                "SELECT * FROM task_runs WHERE id = ?", (int(run_id),)
            ).fetchone()
            if not row:
                raise HTTPException(status_code=404, detail="Không tìm thấy lượt nhiệm vụ")
            status = str(row["status"])
            if status == "pending_approval":
                return self._row_to_run(row, now_utc)
            if status != "running":
                raise HTTPException(status_code=409, detail="Nhiệm vụ đã được xử lý")

            self.storage._conn.execute(
                """
                UPDATE task_runs
                SET status = 'pending_approval', finished_at = ?
                WHERE id = ?
                """,
                (now_utc.isoformat(), int(run_id)),
            )
            self.storage._conn.commit()
            updated = self.storage._conn.execute(
                "SELECT * FROM task_runs WHERE id = ?", (int(run_id),)
            ).fetchone()
        return self._row_to_run(updated, now_utc)

    def approve_task(
        self,
        run_id: int,
        *,
        outcome: ApprovalOutcome,
        approved_by: str = "web",
        note: str = "",
    ) -> tuple[TaskRun, WalletSnapshot]:
        settings = self.storage.get_settings()
        now_utc = self._now_utc()
        now_iso = now_utc.isoformat()
        today = self._today_str()
        clean_note = note.strip()[:200]
        actor = "parent_device" if approved_by == "device" else "parent_web"

        with self.storage._lock:
            self._auto_finish_expired_runs_locked(now_utc)
            conn = self.storage._conn
            row = conn.execute("SELECT * FROM task_runs WHERE id = ?", (int(run_id),)).fetchone()
            if not row:
                raise HTTPException(status_code=404, detail="Không tìm thấy lượt nhiệm vụ")
            if str(row["status"]) not in ("running", "pending_approval"):
                raise HTTPException(status_code=409, detail="Nhiệm vụ này đã được duyệt hoặc hủy rồi")

            wrow = conn.execute(
                "SELECT carrots, stars, onboarding_started_date FROM wallet_state WHERE id = 1"
            ).fetchone()
            cur_carrots = int(wrow["carrots"])
            cur_stars = int(wrow["stars"])
            onboarding_started = str(wrow["onboarding_started_date"])
            onboarding_active, _ = self._compute_onboarding(onboarding_started, settings)

            task_id = str(row["task_id"])
            task_name = str(row["task_name"])
            run_date = str(row["local_date"]) or today
            finished_at = row["finished_at"] or now_iso

            carrots_delta = 0
            streak_bonus = 0
            new_status = "cancelled"

            if outcome == "good":
                new_status = "approved_good"
                base_reward = max(0, int(row["reward_carrots"]))

                trow = conn.execute(
                    "SELECT current_streak, last_good_date FROM task_definitions WHERE id = ?",
                    (task_id,),
                ).fetchone()
                if trow:
                    old_streak = int(trow["current_streak"])
                    last_good = trow["last_good_date"]
                    new_streak = old_streak
                    incremented = False
                    if last_good != run_date:
                        try:
                            prev_day = (date.fromisoformat(run_date) - timedelta(days=1)).isoformat()
                        except ValueError:
                            prev_day = ""
                        if last_good == prev_day:
                            new_streak = old_streak + 1
                        else:
                            new_streak = 1
                        incremented = True
                        conn.execute(
                            """
                            UPDATE task_definitions
                            SET current_streak = ?, last_good_date = ?
                            WHERE id = ?
                            """,
                            (new_streak, run_date, task_id),
                        )
                    if (
                        incremented
                        and settings.streak_bonus_carrots > 0
                        and settings.streak_bonus_days >= 2
                        and new_streak > 0
                        and (new_streak % settings.streak_bonus_days == 0)
                    ):
                        streak_bonus = settings.streak_bonus_carrots

                carrots_delta = base_reward + streak_bonus
                cur_carrots += base_reward
                if base_reward > 0:
                    self._insert_ledger_locked(
                        created_at=now_iso,
                        local_date=today,
                        kind="task_good",
                        carrots_delta=base_reward,
                        stars_delta=0,
                        carrots_after=cur_carrots,
                        stars_after=cur_stars,
                        ref_task_run_id=int(run_id),
                        actor=actor,
                        note=clean_note or f"Hoàn thành tốt: {task_name}",
                    )
                if streak_bonus > 0:
                    cur_carrots += streak_bonus
                    self._insert_ledger_locked(
                        created_at=now_iso,
                        local_date=today,
                        kind="streak_bonus",
                        carrots_delta=streak_bonus,
                        stars_delta=0,
                        carrots_after=cur_carrots,
                        stars_after=cur_stars,
                        ref_task_run_id=int(run_id),
                        actor="system",
                        note=f"Thưởng chuỗi {settings.streak_bonus_days} ngày: {task_name}",
                    )

                conn.execute(
                    "UPDATE wallet_state SET carrots = ?, updated_at = ? WHERE id = 1",
                    (cur_carrots, now_iso),
                )

            elif outcome == "bad":
                new_status = "approved_bad"
                conn.execute(
                    "UPDATE task_definitions SET current_streak = 0 WHERE id = ?",
                    (task_id,),
                )
                raw_penalty = max(0, int(row["penalty_carrots"]))
                _, deducted_today, _ = self._get_daily_locked(today)

                if onboarding_active:
                    actual_deduct = 0
                    reason = clean_note or f"Chưa tốt ({task_name}) — tuần làm quen không trừ"
                elif raw_penalty == 0:
                    actual_deduct = 0
                    reason = clean_note or f"Nhắc nhở: {task_name}"
                else:
                    remaining_cap = max(0, settings.max_daily_deduction - deducted_today)
                    actual_deduct = min(raw_penalty, remaining_cap, cur_carrots)
                    reason = clean_note or f"Chưa tốt: {task_name}"
                    if actual_deduct < raw_penalty and remaining_cap < raw_penalty:
                        reason = f"{reason} (đã chạm trần trừ {settings.max_daily_deduction}/ngày)"

                carrots_delta = -actual_deduct
                cur_carrots = max(0, cur_carrots - actual_deduct)
                if actual_deduct > 0:
                    self._upsert_daily_locked(today, deducted_delta=actual_deduct)
                conn.execute(
                    "UPDATE wallet_state SET carrots = ?, updated_at = ? WHERE id = 1",
                    (cur_carrots, now_iso),
                )
                self._insert_ledger_locked(
                    created_at=now_iso,
                    local_date=today,
                    kind="task_bad",
                    carrots_delta=-actual_deduct,
                    stars_delta=0,
                    carrots_after=cur_carrots,
                    stars_after=cur_stars,
                    ref_task_run_id=int(run_id),
                    actor=actor,
                    note=reason,
                )

            else:
                new_status = "cancelled"

            conn.execute(
                """
                UPDATE task_runs
                SET status = ?, finished_at = ?, approved_at = ?, approved_by = ?,
                    note = ?, carrots_delta = ?, streak_bonus = ?
                WHERE id = ?
                """,
                (
                    new_status,
                    finished_at,
                    now_iso,
                    approved_by,
                    clean_note,
                    carrots_delta,
                    streak_bonus,
                    int(run_id),
                ),
            )
            conn.commit()
            updated = conn.execute("SELECT * FROM task_runs WHERE id = ?", (int(run_id),)).fetchone()
            wallet = self._build_wallet_locked(settings)

        return self._row_to_run(updated, now_utc), wallet

    def adjust_wallet(
        self,
        *,
        delta: int,
        actor: str = "parent_web",
        note: str = "",
    ) -> WalletSnapshot:
        if delta == 0:
            raise HTTPException(status_code=400, detail="Số cà rốt điều chỉnh phải khác 0")
        settings = self.storage.get_settings()
        now_iso = self._now_utc().isoformat()
        today = self._today_str()
        clean_note = note.strip()[:200] or (
            "Bố mẹ thưởng thêm" if delta > 0 else "Bố mẹ trừ tay"
        )

        with self.storage._lock:
            conn = self.storage._conn
            wrow = conn.execute("SELECT carrots, stars FROM wallet_state WHERE id = 1").fetchone()
            cur_carrots = int(wrow["carrots"])
            cur_stars = int(wrow["stars"])

            new_carrots = max(0, cur_carrots + int(delta))
            actual_delta = new_carrots - cur_carrots

            conn.execute(
                "UPDATE wallet_state SET carrots = ?, updated_at = ? WHERE id = 1",
                (new_carrots, now_iso),
            )
            self._insert_ledger_locked(
                created_at=now_iso,
                local_date=today,
                kind="manual_adjust",
                carrots_delta=actual_delta,
                stars_delta=0,
                carrots_after=new_carrots,
                stars_after=cur_stars,
                actor=actor,
                note=clean_note,
            )
            conn.commit()
            return self._build_wallet_locked(settings)

    def reset_onboarding(self, *, refill_start_carrots: bool = False) -> WalletSnapshot:
        settings = self.storage.get_settings()
        now_iso = self._now_utc().isoformat()
        today = self._today_str()
        with self.storage._lock:
            conn = self.storage._conn
            wrow = conn.execute("SELECT carrots, stars FROM wallet_state WHERE id = 1").fetchone()
            cur_carrots = int(wrow["carrots"])
            cur_stars = int(wrow["stars"])
            new_carrots = cur_carrots
            if refill_start_carrots and cur_carrots < settings.onboarding_start_carrots:
                new_carrots = settings.onboarding_start_carrots
                self._insert_ledger_locked(
                    created_at=now_iso,
                    local_date=today,
                    kind="onboarding_init",
                    carrots_delta=new_carrots - cur_carrots,
                    stars_delta=0,
                    carrots_after=new_carrots,
                    stars_after=cur_stars,
                    actor="parent_web",
                    note="Đặt lại tuần làm quen",
                )
            conn.execute(
                "UPDATE wallet_state SET carrots = ?, onboarding_started_date = ?, updated_at = ? WHERE id = 1",
                (new_carrots, today, now_iso),
            )
            conn.commit()
            return self._build_wallet_locked(settings)

    def commit_listening_turn(
        self,
        *,
        story_id: Optional[str] = None,
        story_title: Optional[str] = None,
        reason: str = "turn",
    ) -> ListeningCommitResponse:
        settings = self.storage.get_settings()
        now_iso = self._now_utc().isoformat()
        today = self._today_str()

        with self.storage._lock:
            conn = self.storage._conn
            wallet_before = self._build_wallet_locked(settings)
            if not wallet_before.can_listen:
                return ListeningCommitResponse(
                    ok=True,
                    allowed=False,
                    blocked_reason=wallet_before.listening_blocked_reason,
                    wallet=wallet_before,
                )

            new_carrots = max(0, wallet_before.carrots - 1)
            self._upsert_daily_locked(today, turns_delta=1)
            conn.execute(
                "UPDATE wallet_state SET carrots = ?, updated_at = ? WHERE id = 1",
                (new_carrots, now_iso),
            )
            note = f"Nghe truyện: {story_title}" if story_title else "Dùng 1 lượt nghe truyện"
            if reason == "switch":
                note = f"Đổi truyện: {story_title}" if story_title else "Đổi truyện khác (-1 cà rốt)"
            self._insert_ledger_locked(
                created_at=now_iso,
                local_date=today,
                kind="story_turn",
                carrots_delta=-1,
                stars_delta=0,
                carrots_after=new_carrots,
                stars_after=wallet_before.stars,
                story_id=story_id,
                story_title=story_title,
                actor="child_device",
                note=note,
            )
            conn.commit()
            wallet_after = self._build_wallet_locked(settings)
            return ListeningCommitResponse(
                ok=True,
                allowed=True,
                blocked_reason="",
                wallet=wallet_after,
            )

    def complete_story_listening(
        self,
        *,
        story_id: Optional[str] = None,
        story_title: Optional[str] = None,
    ) -> ListeningCompleteResponse:
        settings = self.storage.get_settings()
        now_iso = self._now_utc().isoformat()
        today = self._today_str()

        with self.storage._lock:
            conn = self.storage._conn
            wrow = conn.execute("SELECT carrots, stars FROM wallet_state WHERE id = 1").fetchone()
            cur_carrots = int(wrow["carrots"])
            cur_stars = int(wrow["stars"]) + 1
            self._upsert_daily_locked(today, completed_delta=1)

            self._insert_ledger_locked(
                created_at=now_iso,
                local_date=today,
                kind="story_star",
                carrots_delta=0,
                stars_delta=1,
                carrots_after=cur_carrots,
                stars_after=cur_stars,
                story_id=story_id,
                story_title=story_title,
                actor="child_device",
                note=f"Nghe trọn truyện: {story_title}" if story_title else "Nghe trọn truyện (+1 sao)",
            )

            carrot_converted = False
            threshold = max(1, settings.stars_per_carrot)
            if cur_stars >= threshold:
                earned = cur_stars // threshold
                spent_stars = earned * threshold
                cur_stars -= spent_stars
                cur_carrots += earned
                carrot_converted = True
                self._insert_ledger_locked(
                    created_at=now_iso,
                    local_date=today,
                    kind="star_convert",
                    carrots_delta=earned,
                    stars_delta=-spent_stars,
                    carrots_after=cur_carrots,
                    stars_after=cur_stars,
                    actor="system",
                    note=f"Đổi {spent_stars} ngôi sao lấy +{earned} cà rốt",
                )

            conn.execute(
                "UPDATE wallet_state SET carrots = ?, stars = ?, updated_at = ? WHERE id = 1",
                (cur_carrots, cur_stars, now_iso),
            )
            conn.commit()
            wallet = self._build_wallet_locked(settings)

        return ListeningCompleteResponse(
            ok=True,
            star_awarded=True,
            carrot_converted=carrot_converted,
            wallet=wallet,
        )

    def _pick_suggested_task(self, tasks: list[TaskDefinition]) -> Optional[TaskDefinition]:
        enabled = [t for t in tasks if t.enabled]
        if not enabled:
            return None
        hour = self._now_local().hour
        today = self._today_str()
        if 6 <= hour < 10:
            pref = ("brush", "eat", "tidy", "bedtime")
        elif 10 <= hour < 14:
            pref = ("eat", "tidy", "brush", "bedtime")
        elif 14 <= hour < 19:
            pref = ("tidy", "eat", "brush", "bedtime")
        else:
            pref = ("brush", "bedtime", "tidy", "eat")

        by_id = {t.id: t for t in enabled}
        # Prefer an enabled task matching time of day that hasn't been done today yet
        for tid in pref:
            t = by_id.get(tid)
            if t and t.last_good_date != today:
                return t
        for tid in pref:
            if tid in by_id:
                return by_id[tid]
        return enabled[0]

    def get_device_sync(self) -> DeviceMissionSyncResponse:
        settings = self.storage.get_settings()
        now_utc = self._now_utc()
        with self.storage._lock:
            self._auto_finish_expired_runs_locked(now_utc)
            conn = self.storage._conn
            wallet = self._build_wallet_locked(settings)
            task_rows = conn.execute(
                "SELECT * FROM task_definitions ORDER BY sort_order ASC, id ASC"
            ).fetchall()
            tasks = [self._row_to_task(r) for r in task_rows]

            active_row = conn.execute(
                "SELECT * FROM task_runs WHERE status = 'running' ORDER BY id DESC LIMIT 1"
            ).fetchone()
            active_run = self._row_to_run(active_row, now_utc) if active_row else None

            pending_rows = conn.execute(
                "SELECT * FROM task_runs WHERE status = 'pending_approval' ORDER BY id DESC LIMIT 5"
            ).fetchall()
            pending_runs = [self._row_to_run(r, now_utc) for r in pending_rows]

            latest_row = conn.execute(
                """
                SELECT * FROM task_runs
                WHERE status IN ('approved_good', 'approved_bad')
                ORDER BY id DESC LIMIT 1
                """
            ).fetchone()
            latest_result = self._row_to_run(latest_row, now_utc) if latest_row else None

        return DeviceMissionSyncResponse(
            wallet=wallet,
            tasks=tasks,
            active_run=active_run,
            pending_runs=pending_runs,
            latest_result=latest_result,
            suggested_task=self._pick_suggested_task(tasks),
            rules=self._build_rules(settings),
        )

    def get_daily_summaries(self, days: int = 7) -> list[DailySummaryItem]:
        safe_days = max(1, min(int(days), 30))
        today_d = self._now_local().date()
        date_list = [(today_d - timedelta(days=i)).isoformat() for i in range(safe_days)]
        min_date = date_list[-1]

        with self.storage._lock:
            conn = self.storage._conn
            runs = conn.execute(
                "SELECT local_date, status FROM task_runs WHERE local_date >= ?",
                (min_date,),
            ).fetchall()
            ledgers = conn.execute(
                "SELECT local_date, kind, carrots_delta, story_title FROM wallet_ledger WHERE local_date >= ?",
                (min_date,),
            ).fetchall()
            dailies = conn.execute(
                "SELECT local_date, turns_used, carrots_deducted, stories_completed FROM daily_counters WHERE local_date >= ?",
                (min_date,),
            ).fetchall()

        by_date: dict[str, DailySummaryItem] = {
            d: DailySummaryItem(local_date=d) for d in date_list
        }
        for r in runs:
            item = by_date.get(str(r["local_date"]))
            if not item:
                continue
            st = str(r["status"])
            if st == "approved_good":
                item.tasks_good += 1
            elif st == "approved_bad":
                item.tasks_bad += 1
            elif st == "pending_approval":
                item.tasks_pending += 1

        for d in dailies:
            item = by_date.get(str(d["local_date"]))
            if not item:
                continue
            item.turns_used = int(d["turns_used"])
            item.carrots_deducted = int(d["carrots_deducted"])
            item.stories_completed = int(d["stories_completed"])

        for l in ledgers:
            item = by_date.get(str(l["local_date"]))
            if not item:
                continue
            delta = int(l["carrots_delta"])
            if delta > 0 and str(l["kind"]) in ("task_good", "streak_bonus", "star_convert", "manual_adjust"):
                item.carrots_earned += delta
            stitle = l["story_title"]
            if stitle and str(l["kind"]) in ("story_turn", "story_star") and stitle not in item.stories:
                item.stories.append(str(stitle))

        return [by_date[d] for d in date_list]

    def get_parent_overview(self, days: int = 7) -> ParentMissionOverviewResponse:
        settings = self.storage.get_settings()
        now_utc = self._now_utc()
        with self.storage._lock:
            self._auto_finish_expired_runs_locked(now_utc)
            conn = self.storage._conn
            wallet = self._build_wallet_locked(settings)
            tasks = [
                self._row_to_task(r)
                for r in conn.execute(
                    "SELECT * FROM task_definitions ORDER BY sort_order ASC, id ASC"
                ).fetchall()
            ]
            active_row = conn.execute(
                "SELECT * FROM task_runs WHERE status = 'running' ORDER BY id DESC LIMIT 1"
            ).fetchone()
            active_run = self._row_to_run(active_row, now_utc) if active_row else None
            pending_runs = [
                self._row_to_run(r, now_utc)
                for r in conn.execute(
                    "SELECT * FROM task_runs WHERE status = 'pending_approval' ORDER BY id DESC LIMIT 20"
                ).fetchall()
            ]
            recent_runs = [
                self._row_to_run(r, now_utc)
                for r in conn.execute(
                    "SELECT * FROM task_runs ORDER BY id DESC LIMIT 30"
                ).fetchall()
            ]
            recent_ledger = [
                self._row_to_ledger(r)
                for r in conn.execute(
                    "SELECT * FROM wallet_ledger ORDER BY id DESC LIMIT 40"
                ).fetchall()
            ]

        daily_summaries = self.get_daily_summaries(days=days)
        return ParentMissionOverviewResponse(
            wallet=wallet,
            tasks=tasks,
            active_run=active_run,
            pending_runs=pending_runs,
            recent_runs=recent_runs,
            recent_ledger=recent_ledger,
            daily_summaries=daily_summaries,
            rules=self._build_rules(settings),
        )
