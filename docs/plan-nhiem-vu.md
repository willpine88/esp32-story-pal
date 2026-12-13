# Technical Plan: Nhiệm vụ của Bé Thỏ (v0.4.0)

Source of truth: PRD `prd-be-tho-nhiem-vu.md` + owner-locked decisions (29/11/2026).

## 1. Scope & Locked Rules

- **Wallet & currency**: 1 listening turn = 1 carrot (`carrots >= 0`). Finishing a story awards `+1` star; every `stars_per_carrot` (default `5`) stars automatically converts to `+1` carrot.
- **Tasks (configurable)**:
  - `eat` (*Ăn cơm*): 30 min, `+1` / `-1`, tip: *"Ngồi ăn ngoan, tự xúc"*
  - `brush` (*Đánh răng*): 2 min (gentle countdown rhythm cues), `+1` / `0` (reminder only)
  - `tidy` (*Dọn đồ chơi*): 10 min, `+1` / `-1`
  - `bedtime` (*Đi ngủ đúng giờ*): synced to `slot_night_start` (default `20:30`), `+1` (approved when ready/next morning) / `-1`
- **Balance & guardrails**:
  - **7-day onboarding** (`onboarding_days = 7`, `onboarding_start_carrots = 5`): wallet starts at `5` carrots; during onboarding days, `approved_bad` never deducts carrots (`delta = 0`) and still shows encouragement.
  - **Floor & daily deduction cap**: wallet never drops below `0`; at most `max_daily_deduction = 2` carrots deducted per local day (Asia/Ho_Chi_Minh, UTC+7).
  - **3-day streak bonus**: completing a task `"Tốt"` for `streak_bonus_days = 3` consecutive local days awards `+streak_bonus_carrots` (`+1` carrot).
  - **Daily listening cap**: at most `daily_listening_cap = 6` turns/day even if wallet holds more carrots.
  - **No auto-approval**: tasks in `pending_approval` stay pending even after 2+ hours until a parent explicitly approves (`good` / `bad`) or cancels.
- **Story switching**:
  - First `preview_free_sec = 30` s of a story is free preview, up to `max_previews_per_turn = 3` free switches per turn.
  - Passing `30` s commits `1` turn (`-1` carrot, `+1` daily turn).
  - Switching after `30` s (or after exhausting `3` previews) pauses playback and prompts: *"Bé muốn đổi truyện khác à? Sẽ tốn 1 củ cà rốt đó!"* with **`Đổi`** and **`Nghe tiếp`**.
  - All numeric thresholds and task definitions are configurable in the Parent Web UI.
- **Approval v1**: On the ESP32 (reached via horizontal swipe left from Home/Idle with page dots; sensitive actions `Tốt` / `Chưa tốt` / `+1` / `-1` guarded by a configurable `1.5 s` press-and-hold with a filling confirmation ring) AND in the Parent Web UI (no Orca integration in v1).

---

## 2. Data Model

### Backend SQLite (`backend/app/storage.py`)
Single source of truth stored in existing `story_pal.db` using strictly parameterized queries:

1. `wallet_state` (single row `id = 1`):
   - `carrots INTEGER NOT NULL` (initialized to `5`)
   - `stars INTEGER NOT NULL DEFAULT 0`
   - `onboarding_started_date TEXT NOT NULL` (`YYYY-MM-DD`, local UTC+7)
   - `updated_at TEXT NOT NULL`
2. `task_definitions`:
   - `id TEXT PRIMARY KEY`, `name TEXT`, `icon TEXT`, `duration_min INTEGER`, `reward_carrots INTEGER`, `penalty_carrots INTEGER`, `use_night_slot INTEGER`, `tip TEXT`, `enabled INTEGER`, `sort_order INTEGER`, `current_streak INTEGER`, `last_good_date TEXT`
3. `task_runs`:
   - `id INTEGER PRIMARY KEY AUTOINCREMENT`, `task_id TEXT`, `task_name TEXT`, `task_icon TEXT`, `duration_sec INTEGER`, `reward_carrots INTEGER`, `penalty_carrots INTEGER`, `status TEXT` (`running | pending_approval | approved_good | approved_bad | cancelled`), `started_at TEXT`, `ends_at TEXT`, `finished_at TEXT`, `approved_at TEXT`, `approved_by TEXT`, `started_by TEXT`, `note TEXT`, `carrots_delta INTEGER`, `streak_bonus INTEGER`, `local_date TEXT`
4. `wallet_ledger`:
   - `id INTEGER PRIMARY KEY AUTOINCREMENT`, `created_at TEXT`, `local_date TEXT`, `kind TEXT` (`onboarding_init | task_good | task_bad | streak_bonus | manual_adjust | story_turn | story_star | star_convert`), `carrots_delta INTEGER`, `stars_delta INTEGER`, `carrots_after INTEGER`, `stars_after INTEGER`, `ref_task_run_id INTEGER`, `story_id TEXT`, `story_title TEXT`, `actor TEXT`, `note TEXT`
5. `daily_counters`:
   - `local_date TEXT PRIMARY KEY`, `turns_used INTEGER`, `carrots_deducted INTEGER`, `stories_completed INTEGER`
6. `ParentSettings` (extended JSON in `settings` table, backwards-compatible defaults):
   - `preview_free_sec` (30), `max_previews_per_turn` (3), `stars_per_carrot` (5), `daily_listening_cap` (6), `max_daily_deduction` (2), `onboarding_days` (7), `onboarding_start_carrots` (5), `streak_bonus_days` (3), `streak_bonus_carrots` (1), `parent_confirm_hold_ms` (1500, `0` = instant tap).

### Firmware Local Cache (NVS + RAM)
- Cached `mission_state_t` in `app_state` + persisted snapshot in NVS (`mission` namespace: `carrots`, `stars`, `turns_used_today`, `daily_cap`, `last_result_id`) so short Wi-Fi drops keep wallet display and active task countdowns running smoothly, then reconcile on reconnect.

---

## 3. Backend API

### Device Endpoints (`X-Device-Token` enforced when configured)
- `GET /api/device/config` — existing endpoint preserved (logs `fw=0.4.0&mode=...&slot=...&time=...`), extended with mission rule thresholds (`preview_free_sec`, `max_previews_per_turn`, `stars_per_carrot`, `daily_listening_cap`).
- `GET /api/device/missions/sync` — lightweight (~1 KB) poll every ~4 s returning `{wallet, tasks, active_run, pending_runs, latest_result, suggested_task}` with server-computed `remaining_sec`.
- `POST /api/device/tasks/start` — parent starts a task from device (`{task_id}`).
- `POST /api/device/tasks/{run_id}/finish` — countdown hit 0 or child tapped "Xong rồi!" -> moves `running` -> `pending_approval`.
- `POST /api/device/tasks/{run_id}/approve` — parent approves on device (`{outcome: "good"|"bad"|"cancel", note?}`).
- `POST /api/device/wallet/adjust` — parent +/- 1 carrot from device (`{delta, note?}`).
- `POST /api/device/listening/commit` — commits 1 listening turn (deducts 1 carrot, increments `turns_used_today`, checks cap/balance, writes ledger).
- `POST /api/device/listening/complete` — awards `+1` star on story completion (auto-converts `stars_per_carrot` stars -> `+1` carrot).
- `POST /api/voice/turn` & `POST /api/story/next` — enriched with `wallet` snapshot and listening eligibility check (`blocked_reason: "no_carrots" | "daily_cap" | null`) so out-of-carrots / daily-cap states are enforced server-side as well as on-device.

### Parent Web UI Endpoints
- `GET /api/parent/missions/overview` — wallet, onboarding badge, today's counters, tasks with streaks, active/pending runs, daily & 7-day summary, recent ledger + story history.
- `GET/PUT /api/parent/tasks` & `POST /api/parent/tasks/{task_id}` — update task definitions (name, duration, reward, penalty, enabled, tip, use_night_slot).
- `POST /api/parent/tasks/start` — start a task run immediately on device.
- `POST /api/parent/tasks/{run_id}/finish` — mark a running task ready for approval.
- `POST /api/parent/tasks/{run_id}/approve` — approve `"good"`, `"bad"`, or `"cancel"` with optional note.
- `POST /api/parent/wallet/adjust` — manual `+/-` carrots with note.
- `POST /api/parent/onboarding/reset` — optional reset of 7-day onboarding start date.
- `GET /api/parent/missions/history?days=7` — daily/weekly breakdown of tasks, outcomes, turns used, and stories listened.

---

## 4. Firmware Screens & State Machine (`v0.4.0`)

### New Pixel Art Sprites (`tools/generate_bunny_sprites.py` -> `bunny_sprites.h`)
- 6 new 4-frame 36×36 bunny states (expanded to 144×144 in PSRAM):
  `TASK_EAT`, `TASK_BRUSH`, `TASK_TIDY`, `TASK_BEDTIME`, `CELEBRATE`, `ENCOURAGE`.
- 2 crisp 16×16 pixel icons (expanded to 24×24 in PSRAM): `ICON_CARROT`, `ICON_STAR` (avoids missing emoji glyphs in `font_vn_16`/`font_vn_20`).

### State Machine Additions (`app_mode_t`)
- Preserved: `IDLE`, `LISTENING`, `THINKING`, `PLAYING`, `REJECT`, `SLEEP`, `OTA`.
- Added:
  - `APP_MODE_TASK_ACTIVE`: countdown ring draining smoothly, Bé Thỏ performing the specific chore, `MM:SS` timer, 5-minute warning chime + banner (`<= 5 min`), gentle 30 s rhythm chimes for `brush`, `"Xong rồi!"` button.
  - `APP_MODE_TASK_PENDING`: bell chime played on transition; shows *"Chờ bố mẹ duyệt"* with task name and `"Về màn chính"` button (task stays `pending_approval` in backend and Parent Menu).
  - `APP_MODE_TASK_RESULT`: shows `CELEBRATE` (fireworks + happy melody + `+X` carrots / streak badge) or `ENCOURAGE` (*"Lần sau mình cố nhé!"* + gentle chime), auto-returns to `IDLE` after 8 s or tap.
  - `APP_MODE_NO_CARROTS`: shows *"Hết cà rốt rồi! Làm nhiệm vụ để có thêm nhé"* + suggested task pill (or *"Hôm nay nghe đủ lượt rồi!"* on daily cap).
  - `APP_MODE_PARENT_HOME`: full-screen Parent screen reached by **swiping left** from Home/Idle (or Pending/Active/Sleep/No-Carrots), with **swipe right** to go back and discoverable **page dots** at the bottom of Home & Parent screens. Includes 3 tabs — **Việc** (approve pending `Tốt / Chưa tốt`, manage running, or start any of the 4 tasks), **Ví** (`+1 / -1` carrots + summary), **Máy** (version/Wi-Fi/IP/volume + `Kiểm tra OTA`). To prevent accidental child self-approval, `Tốt`, `Chưa tốt`, `+1`, and `-1` require a `1.5 s` press-and-hold with a visible filling confirmation ring (configurable via `parent_confirm_hold_ms` in Parent Web UI; `0` disables hold).
- Overlays:
  - **Story-Switch Confirm Modal** (over `PLAYING`): pauses audio, asks *"Bé muốn đổi truyện khác à? Sẽ tốn 1 củ cà rốt đó!"*, buttons **`Đổi`** / **`Nghe tiếp`**.
- **Home (`IDLE`) & Time-of-Day (`SLEEP`)**: keep all 5 day slots + neutral screen intact, adding a compact `[carrot_icon] N  [star_icon] S/5` wallet pill and subtle bottom page dots (`● ○`) indicating swipe-left access to Parent screen.

---

## 5. OTA Rollout Plan

1. Sync updated `backend/` to `dev` (`192.168.88.237:~/esp32-story-pal/backend`), rebuild & restart Docker container (`docker compose up -d --build`), verify `/api/health` and `/api/parent/missions/overview`.
2. Bump firmware version to `0.4.0` in `firmware/CMakeLists.txt` and `firmware/main/app_state.h`; build with ESP-IDF 5.5 (`idf.py build`).
3. Upload `firmware/build/story_pal.bin` as version `0.4.0` to `http://192.168.88.237:8420/api/parent/ota/upload`.
4. Confirm device (`192.168.88.239`) downloads OTA, verifies SHA-256, reboots, cancels rollback, and logs `GET /api/device/config?fw=0.4.0...` in `docker logs esp32-story-pal-backend`.

---

## 6. Test & Security Verification Plan

### Automated Tests (`pytest`)
- Wallet initialization (5 carrots, onboarding active for 7 days, no deductions during onboarding).
- Rewards & penalties after onboarding: `+1`/`-1`, `brush` penalty `0`, wallet floor `>= 0`, daily deduction cap `<= 2`, 3-day streak bonus `+1` (and streak reset on miss/fail).
- Task lifecycle: start (web & device), bedtime night-slot duration calculation, finish -> `pending_approval` remains pending past 2 hours (no auto-change), approve good/bad/cancel, manual adjust with note.
- Story switching & listening rules: preview window (`< 30 s`, max 3), turn commit (`-1` carrot, daily cap `6`), story completion (`+1` star, `5` stars -> `+1` carrot), out-of-carrots & daily-cap blocking.
- Settings CRUD for all configurable numbers & task definitions; daily/weekly history aggregation.
- Existing 30 backend tests continue passing without regressions.

### Security Verification (per `mandatory-secure-web-skills`)
- All SQLite queries strictly parameterized (zero string interpolation of user inputs).
- All Parent Web UI DOM updates use `textContent`, `createElement`, and `replaceChildren` (zero `innerHTML`/`outerHTML`/`document.write`, zero `alert()`/`confirm()`/`prompt()`).
- Strict CSP, `X-Content-Type-Options: nosniff`, `X-Frame-Options: DENY`, `Permissions-Policy`, rate limiting, and `X-Device-Token` verification preserved on all new device APIs; LAN-only Parent UI security rationale documented with `TODO(security)`.
- Pydantic input validation bounds on all numeric settings, task IDs, notes, and outcomes.

### Firmware & Visual Verification
- Clean ESP-IDF 5.5 build for `esp32s3` with zero errors and check binary/PSRAM size.
- Render 360×360 round LCD preview PNG (`tools/preview_missions.png`) covering Home+Wallet, Task Countdown (Eat/Brush/Tidy/Bedtime), Pending Approval, Celebration, Encouragement, Story-Switch Confirm, Out-of-Carrots, and Parent Approval Menu.
- Live OTA verification via `dev` backend logs (`fw=0.4.0`).
- Document clearly what remains unverified physically (touch ergonomics, speaker chime loudness, live voice + switch confirmation on device screen).
