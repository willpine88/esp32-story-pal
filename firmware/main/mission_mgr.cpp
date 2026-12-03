/* SPDX-License-Identifier: Apache-2.0
 * Mission, wallet, countdown timer, parent approval, and story-switch coordinator. */
#include "mission_mgr.h"

#include <stdio.h>
#include <string.h>
#include "app_state.h"
#include "audio_hw.h"
#include "audio_player.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "net_client.h"
#include "nvs.h"
#include "voice_vad.h"

static const char *TAG = "mission_mgr";

namespace {

enum CmdType {
    CMD_START_TASK = 1,
    CMD_FINISH_RUN,
    CMD_CANCEL_RUN,
    CMD_APPROVE_RUN,
    CMD_ADJUST_WALLET,
    CMD_COMMIT_TURN,
    CMD_COMPLETE_STORY,
    CMD_PLAY_CHIME,
};

struct MissionCmd {
    CmdType type;
    int int_arg;
    bool bool_arg;
    char str1[48];
    char str2[128];
};

QueueHandle_t s_cmd_q = nullptr;
int s_last_seen_result_id = -1; /* -1 = uninitialized (will seed on first sync) */
int s_pending_finish_run_id = 0;

task_icon_t parse_icon(const char *s)
{
    if (!s) return TASK_ICON_STAR;
    if (strcmp(s, "eat") == 0) return TASK_ICON_EAT;
    if (strcmp(s, "brush") == 0) return TASK_ICON_BRUSH;
    if (strcmp(s, "tidy") == 0) return TASK_ICON_TIDY;
    if (strcmp(s, "bedtime") == 0) return TASK_ICON_BEDTIME;
    return TASK_ICON_STAR;
}

void load_last_result_id_nvs(void)
{
    nvs_handle_t h = 0;
    if (nvs_open("mission", NVS_READONLY, &h) != ESP_OK) return;
    int32_t v = 0;
    if (nvs_get_i32(h, "last_res_id", &v) == ESP_OK && v >= 0) {
        s_last_seen_result_id = (int)v;
    }
    nvs_close(h);
}

void save_last_result_id_nvs(int id)
{
    if (id < 0) return;
    nvs_handle_t h = 0;
    if (nvs_open("mission", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, "last_res_id", id);
    nvs_commit(h);
    nvs_close(h);
}

void play_chime_now(mission_chime_t kind)
{
    /* Never interrupt an active story/voice capture unless we stopped audio first */
    app_mode_t m = app_state_get_mode();
    if (m == APP_MODE_LISTENING || m == APP_MODE_OTA) return;
    int vol = app_state_get_volume();
    switch (kind) {
    case MISSION_CHIME_CELEBRATE: audio_hw_play_chime_celebrate(vol); break;
    case MISSION_CHIME_ENCOURAGE: audio_hw_play_chime_encourage(vol); break;
    default:                      audio_hw_play_chime_bell(vol); break;
    }
}

void parse_wallet_json(const cJSON *jw, const cJSON *jsug, wallet_state_t *out)
{
    if (!jw || !cJSON_IsObject(jw) || !out) return;
    app_state_get_wallet(out);

    const cJSON *j_c = cJSON_GetObjectItemCaseSensitive(jw, "carrots");
    const cJSON *j_s = cJSON_GetObjectItemCaseSensitive(jw, "stars");
    const cJSON *j_spc = cJSON_GetObjectItemCaseSensitive(jw, "stars_per_carrot");
    const cJSON *j_tu = cJSON_GetObjectItemCaseSensitive(jw, "turns_used_today");
    const cJSON *j_dc = cJSON_GetObjectItemCaseSensitive(jw, "daily_listening_cap");
    const cJSON *j_dt = cJSON_GetObjectItemCaseSensitive(jw, "carrots_deducted_today");
    const cJSON *j_md = cJSON_GetObjectItemCaseSensitive(jw, "max_daily_deduction");
    const cJSON *j_ob = cJSON_GetObjectItemCaseSensitive(jw, "onboarding_active");
    const cJSON *j_od = cJSON_GetObjectItemCaseSensitive(jw, "onboarding_days_left");
    const cJSON *j_cl = cJSON_GetObjectItemCaseSensitive(jw, "can_listen");
    const cJSON *j_br = cJSON_GetObjectItemCaseSensitive(jw, "listening_blocked_reason");

    if (cJSON_IsNumber(j_c)) out->carrots = j_c->valueint;
    if (cJSON_IsNumber(j_s)) out->stars = j_s->valueint;
    if (cJSON_IsNumber(j_spc)) out->stars_per_carrot = j_spc->valueint;
    if (cJSON_IsNumber(j_tu)) out->turns_used_today = j_tu->valueint;
    if (cJSON_IsNumber(j_dc)) out->daily_listening_cap = j_dc->valueint;
    if (cJSON_IsNumber(j_dt)) out->carrots_deducted_today = j_dt->valueint;
    if (cJSON_IsNumber(j_md)) out->max_daily_deduction = j_md->valueint;
    if (cJSON_IsBool(j_ob)) out->onboarding_active = cJSON_IsTrue(j_ob);
    if (cJSON_IsNumber(j_od)) out->onboarding_days_left = j_od->valueint;
    if (cJSON_IsBool(j_cl)) out->can_listen = cJSON_IsTrue(j_cl);
    if (cJSON_IsString(j_br)) {
        utf8_copy(out->blocked_reason, sizeof(out->blocked_reason), j_br->valuestring);
    }
    if (jsug && cJSON_IsObject(jsug)) {
        const cJSON *sn = cJSON_GetObjectItemCaseSensitive(jsug, "name");
        const cJSON *sr = cJSON_GetObjectItemCaseSensitive(jsug, "reward_carrots");
        if (cJSON_IsString(sn)) {
            utf8_copy(out->suggested_task_name, sizeof(out->suggested_task_name), sn->valuestring);
        }
        if (cJSON_IsNumber(sr)) out->suggested_task_reward = sr->valueint;
    }
    out->synced_once = true;
}

void parse_run_json(const cJSON *jr, mission_run_state_t *out, bool is_active)
{
    memset(out, 0, sizeof(*out));
    if (!jr || !cJSON_IsObject(jr)) return;
    const cJSON *j_id = cJSON_GetObjectItemCaseSensitive(jr, "id");
    const cJSON *j_tid = cJSON_GetObjectItemCaseSensitive(jr, "task_id");
    const cJSON *j_tn = cJSON_GetObjectItemCaseSensitive(jr, "task_name");
    const cJSON *j_ic = cJSON_GetObjectItemCaseSensitive(jr, "task_icon");
    const cJSON *j_dur = cJSON_GetObjectItemCaseSensitive(jr, "duration_sec");
    const cJSON *j_rem = cJSON_GetObjectItemCaseSensitive(jr, "remaining_sec");
    const cJSON *j_rew = cJSON_GetObjectItemCaseSensitive(jr, "reward_carrots");
    const cJSON *j_pen = cJSON_GetObjectItemCaseSensitive(jr, "penalty_carrots");

    if (cJSON_IsNumber(j_id)) out->id = j_id->valueint;
    if (cJSON_IsString(j_tid)) utf8_copy(out->task_id, sizeof(out->task_id), j_tid->valuestring);
    if (cJSON_IsString(j_tn)) utf8_copy(out->task_name, sizeof(out->task_name), j_tn->valuestring);
    if (cJSON_IsString(j_ic)) out->icon = parse_icon(j_ic->valuestring);
    if (cJSON_IsNumber(j_dur)) out->duration_sec = j_dur->valueint;
    if (cJSON_IsNumber(j_rem)) out->remaining_sec = j_rem->valueint;
    if (cJSON_IsNumber(j_rew)) out->reward_carrots = j_rew->valueint;
    if (cJSON_IsNumber(j_pen)) out->penalty_carrots = j_pen->valueint;
    out->active = is_active;
    out->pending = !is_active;
    out->anchor_us = esp_timer_get_time();
    out->anchor_remaining_sec = out->remaining_sec;
}

void trigger_result_screen(int run_id, bool is_good, bool is_star_bonus, const char *task_name,
                           int carrots_delta, int streak_bonus, const char *note)
{
    mission_result_state_t rv = {};
    rv.run_id = run_id;
    rv.is_good = is_good;
    rv.is_star_bonus = is_star_bonus;
    utf8_copy(rv.task_name, sizeof(rv.task_name), task_name ? task_name : "");
    rv.carrots_delta = carrots_delta;
    rv.streak_bonus = streak_bonus;
    utf8_copy(rv.note, sizeof(rv.note), note ? note : "");
    rv.show_until_us = esp_timer_get_time() + 8000000LL; /* 8s display */

    app_state_set_result_view(&rv);
    app_state_set_mode(APP_MODE_TASK_RESULT);
    play_chime_now(is_good ? MISSION_CHIME_CELEBRATE : MISSION_CHIME_ENCOURAGE);
}

void do_sync_once(char *http_buf, size_t buf_cap)
{
    if (!net_client_is_wifi_ready()) return;
    app_mode_t cur_mode = app_state_get_mode();
    if (cur_mode == APP_MODE_OTA || cur_mode == APP_MODE_LISTENING) return;

    /* Retry any pending offline finish first */
    if (s_pending_finish_run_id > 0) {
        char fpath[64];
        snprintf(fpath, sizeof(fpath), "/api/device/tasks/%d/finish", s_pending_finish_run_id);
        int st = 0;
        if (net_client_post_json(fpath, "{}", 4000, http_buf, buf_cap, &st) || st == 404 || st == 409) {
            s_pending_finish_run_id = 0;
        }
    }

    char path[320];
    snprintf(path, sizeof(path), "/api/device/missions/sync?fw=%s", STORY_PAL_APP_VERSION);
    net_client_append_battery_query(path, sizeof(path));
    int status = 0;
    if (!net_client_get_json(path, 4500, http_buf, buf_cap, &status)) {
        return;
    }

    cJSON *root = cJSON_Parse(http_buf);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return;
    }

    /* 1. Wallet + suggested task */
    const cJSON *jw = cJSON_GetObjectItemCaseSensitive(root, "wallet");
    const cJSON *jsug = cJSON_GetObjectItemCaseSensitive(root, "suggested_task");
    if (cJSON_IsObject(jw)) {
        wallet_state_t w = {};
        parse_wallet_json(jw, jsug, &w);
        app_state_set_wallet(&w);
    }

    /* 2. Rules */
    const cJSON *jrules = cJSON_GetObjectItemCaseSensitive(root, "rules");
    if (cJSON_IsObject(jrules)) {
        device_config_t cfg;
        app_state_get_config(&cfg);
        const cJSON *r_prev = cJSON_GetObjectItemCaseSensitive(jrules, "preview_free_sec");
        const cJSON *r_maxp = cJSON_GetObjectItemCaseSensitive(jrules, "max_previews_per_turn");
        const cJSON *r_spc = cJSON_GetObjectItemCaseSensitive(jrules, "stars_per_carrot");
        const cJSON *r_cap = cJSON_GetObjectItemCaseSensitive(jrules, "daily_listening_cap");
        const cJSON *r_hold = cJSON_GetObjectItemCaseSensitive(jrules, "parent_confirm_hold_ms");
        const cJSON *r_rot = cJSON_GetObjectItemCaseSensitive(jrules, "screen_rotation");
        const cJSON *r_bdim = cJSON_GetObjectItemCaseSensitive(jrules, "battery_dim_minutes");
        const cJSON *r_bslp = cJSON_GetObjectItemCaseSensitive(jrules, "battery_sleep_minutes");
        const cJSON *r_bcap = cJSON_GetObjectItemCaseSensitive(jrules, "battery_capacity_mah");
        if (cJSON_IsNumber(r_prev)) cfg.preview_free_sec = r_prev->valueint;
        if (cJSON_IsNumber(r_maxp)) cfg.max_previews_per_turn = r_maxp->valueint;
        if (cJSON_IsNumber(r_spc)) cfg.stars_per_carrot = r_spc->valueint;
        if (cJSON_IsNumber(r_cap)) cfg.daily_listening_cap = r_cap->valueint;
        if (cJSON_IsNumber(r_hold)) cfg.parent_confirm_hold_ms = r_hold->valueint;
        if (cJSON_IsNumber(r_rot)) {
            int r = r_rot->valueint;
            if (r == 0 || r == 90 || r == 180 || r == 270) cfg.screen_rotation = r;
        }
        if (cJSON_IsNumber(r_bdim)) cfg.battery_dim_minutes = r_bdim->valueint;
        if (cJSON_IsNumber(r_bslp)) cfg.battery_sleep_minutes = r_bslp->valueint;
        if (cJSON_IsNumber(r_bcap) && r_bcap->valueint >= 200 && r_bcap->valueint <= 10000) {
            cfg.battery_capacity_mah = r_bcap->valueint;
        }
        app_state_set_config(&cfg);
    }

    /* 3. Task definitions */
    const cJSON *jtasks = cJSON_GetObjectItemCaseSensitive(root, "tasks");
    if (cJSON_IsArray(jtasks)) {
        mission_task_def_t defs[MAX_MISSION_TASKS] = {};
        int count = 0;
        const cJSON *it = nullptr;
        cJSON_ArrayForEach(it, jtasks) {
            if (count >= MAX_MISSION_TASKS) break;
            if (!cJSON_IsObject(it)) continue;
            mission_task_def_t *d = &defs[count];
            const cJSON *id = cJSON_GetObjectItemCaseSensitive(it, "id");
            const cJSON *nm = cJSON_GetObjectItemCaseSensitive(it, "name");
            const cJSON *tp = cJSON_GetObjectItemCaseSensitive(it, "tip");
            const cJSON *ic = cJSON_GetObjectItemCaseSensitive(it, "icon");
            const cJSON *dm = cJSON_GetObjectItemCaseSensitive(it, "duration_min");
            const cJSON *rw = cJSON_GetObjectItemCaseSensitive(it, "reward_carrots");
            const cJSON *pn = cJSON_GetObjectItemCaseSensitive(it, "penalty_carrots");
            const cJSON *sk = cJSON_GetObjectItemCaseSensitive(it, "current_streak");
            const cJSON *en = cJSON_GetObjectItemCaseSensitive(it, "enabled");
            if (cJSON_IsString(id)) utf8_copy(d->id, sizeof(d->id), id->valuestring);
            if (cJSON_IsString(nm)) utf8_copy(d->name, sizeof(d->name), nm->valuestring);
            if (cJSON_IsString(tp)) utf8_copy(d->tip, sizeof(d->tip), tp->valuestring);
            if (cJSON_IsString(ic)) d->icon = parse_icon(ic->valuestring);
            if (cJSON_IsNumber(dm)) d->duration_min = dm->valueint;
            if (cJSON_IsNumber(rw)) d->reward_carrots = rw->valueint;
            if (cJSON_IsNumber(pn)) d->penalty_carrots = pn->valueint;
            if (cJSON_IsNumber(sk)) d->current_streak = sk->valueint;
            d->enabled = !cJSON_IsBool(en) || cJSON_IsTrue(en);
            count++;
        }
        if (count > 0) app_state_set_tasks(defs, count);
    }

    /* Snapshot current active/pending before updating */
    auto *snap = (app_state_snapshot_t *)heap_caps_malloc(
        sizeof(app_state_snapshot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int prev_active_id = 0;
    bool prev_warn5m = false;
    int prev_brush_cue = 0;
    if (snap) {
        app_state_get(snap);
        prev_active_id = snap->active_run.active ? snap->active_run.id : 0;
        prev_warn5m = snap->active_run.warn5m_fired;
        prev_brush_cue = snap->active_run.last_brush_cue_sec;
        heap_caps_free(snap);
    }

    /* 4. Pending runs (first pending run for quick device approval) */
    const cJSON *jpends = cJSON_GetObjectItemCaseSensitive(root, "pending_runs");
    mission_run_state_t pend_run = {};
    if (cJSON_IsArray(jpends) && cJSON_GetArraySize(jpends) > 0) {
        parse_run_json(cJSON_GetArrayItem(jpends, 0), &pend_run, false);
        app_state_set_pending_run(&pend_run);
    } else {
        app_state_set_pending_run(nullptr);
    }

    /* 5. Active running task */
    const cJSON *jact = cJSON_GetObjectItemCaseSensitive(root, "active_run");
    if (cJSON_IsObject(jact)) {
        mission_run_state_t act_run = {};
        parse_run_json(jact, &act_run, true);
        if (act_run.id == prev_active_id) {
            act_run.warn5m_fired = prev_warn5m;
            act_run.last_brush_cue_sec = prev_brush_cue;
        } else {
            /* Brand new task started from Web UI or device! */
            ESP_LOGI(TAG, "Active mission started: #%d %s (%ds)",
                     act_run.id, act_run.task_name, act_run.remaining_sec);
            audio_player_stop_sync();
            app_state_set_active_run(&act_run);
            app_state_set_mode(APP_MODE_TASK_ACTIVE);
            play_chime_now(MISSION_CHIME_BELL);
        }
        app_state_set_active_run(&act_run);
        app_mode_t now_m = app_state_get_mode();
        if (now_m != APP_MODE_TASK_ACTIVE && now_m != APP_MODE_OTA && now_m != APP_MODE_PARENT_HOME) {
            audio_player_stop_sync();
            app_state_set_mode(APP_MODE_TASK_ACTIVE);
        }
    } else {
        app_state_set_active_run(nullptr);
        if (app_state_get_mode() == APP_MODE_TASK_ACTIVE) {
            /* Task ended or was cancelled remotely */
            if (pend_run.pending && pend_run.id == prev_active_id) {
                app_state_set_mode(APP_MODE_TASK_PENDING);
            } else {
                app_state_set_mode(APP_MODE_IDLE);
            }
        }
    }

    /* 6. Latest approved result (celebration / encouragement triggered from Web UI or device) */
    const cJSON *jres = cJSON_GetObjectItemCaseSensitive(root, "latest_result");
    if (cJSON_IsObject(jres)) {
        const cJSON *r_id = cJSON_GetObjectItemCaseSensitive(jres, "id");
        const cJSON *r_st = cJSON_GetObjectItemCaseSensitive(jres, "status");
        const cJSON *r_tn = cJSON_GetObjectItemCaseSensitive(jres, "task_name");
        const cJSON *r_cd = cJSON_GetObjectItemCaseSensitive(jres, "carrots_delta");
        const cJSON *r_sb = cJSON_GetObjectItemCaseSensitive(jres, "streak_bonus");
        const cJSON *r_nt = cJSON_GetObjectItemCaseSensitive(jres, "note");
        if (cJSON_IsNumber(r_id) && cJSON_IsString(r_st)) {
            int rid = r_id->valueint;
            if (s_last_seen_result_id < 0) {
                /* First sync ever on boot: record baseline without replaying old celebration */
                s_last_seen_result_id = rid;
                save_last_result_id_nvs(rid);
            } else if (rid > s_last_seen_result_id) {
                s_last_seen_result_id = rid;
                save_last_result_id_nvs(rid);
                bool is_good = (strcmp(r_st->valuestring, "approved_good") == 0);
                if (app_state_get_mode() != APP_MODE_PLAYING &&
                    app_state_get_mode() != APP_MODE_OTA) {
                    trigger_result_screen(
                        rid,
                        is_good,
                        false,
                        cJSON_IsString(r_tn) ? r_tn->valuestring : "",
                        cJSON_IsNumber(r_cd) ? r_cd->valueint : 0,
                        cJSON_IsNumber(r_sb) ? r_sb->valueint : 0,
                        cJSON_IsString(r_nt) ? r_nt->valuestring : "");
                } else {
                    char msg[96];
                    snprintf(msg, sizeof(msg), is_good ? "Giỏi quá! +%d cà rốt!" : "Lần sau mình cố nhé!",
                             cJSON_IsNumber(r_cd) ? r_cd->valueint : 0);
                    app_state_set_notice(msg, 4000);
                }
            }
        }
    } else if (s_last_seen_result_id < 0) {
        s_last_seen_result_id = 0;
        save_last_result_id_nvs(0);
    }

    cJSON_Delete(root);
}

void tick_local_countdown(char *http_buf, size_t buf_cap)
{
    auto *snap = (app_state_snapshot_t *)heap_caps_malloc(
        sizeof(app_state_snapshot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!snap) return;
    app_state_get(snap);

    int64_t now = esp_timer_get_time();

    /* Auto-dismiss result screen after 8 seconds */
    if (snap->mode == APP_MODE_TASK_RESULT && snap->result_view.show_until_us > 0 &&
        now >= snap->result_view.show_until_us) {
        app_state_set_mode(APP_MODE_IDLE);
    }

    if (snap->active_run.active && snap->mode == APP_MODE_TASK_ACTIVE) {
        mission_run_state_t run = snap->active_run;
        int elapsed_s = (int)((now - run.anchor_us) / 1000000LL);
        int rem = run.anchor_remaining_sec - elapsed_s;
        if (rem < 0) rem = 0;
        run.remaining_sec = rem;

        /* 5-minute gentle reminder */
        if (run.duration_sec > 300 && rem <= 300 && rem > 0 && !run.warn5m_fired) {
            run.warn5m_fired = true;
            app_state_set_active_run(&run);
            app_state_set_notice("Còn 5 phút nữa nha bé!", 4000);
            play_chime_now(MISSION_CHIME_BELL);
        } else if (run.icon == TASK_ICON_BRUSH && rem > 0 && (rem == 90 || rem == 60 || rem == 30) &&
                   run.last_brush_cue_sec != rem) {
            /* Gentle 30-second quadrant rhythm cue for 2-minute toothbrushing */
            run.last_brush_cue_sec = rem;
            app_state_set_active_run(&run);
            app_state_set_notice("Đổi bên chải răng sạch nha!", 2500);
            play_chime_now(MISSION_CHIME_BELL);
        } else {
            app_state_set_active_run(&run);
        }

        if (rem == 0) {
            ESP_LOGI(TAG, "Mission #%d countdown reached 0 -> pending approval", run.id);
            run.active = false;
            run.pending = true;
            app_state_set_active_run(nullptr);
            app_state_set_pending_run(&run);
            app_state_set_mode(APP_MODE_TASK_PENDING);
            play_chime_now(MISSION_CHIME_BELL);

            char fpath[64];
            snprintf(fpath, sizeof(fpath), "/api/device/tasks/%d/finish", run.id);
            int st = 0;
            if (!net_client_post_json(fpath, "{}", 4000, http_buf, buf_cap, &st)) {
                s_pending_finish_run_id = run.id;
            }
        }
    }

    heap_caps_free(snap);
}

void handle_cmd(const MissionCmd &cmd, char *http_buf, size_t buf_cap)
{
    int st = 0;
    switch (cmd.type) {
    case CMD_START_TASK: {
        char body[96];
        snprintf(body, sizeof(body), "{\"task_id\":\"%s\"}", cmd.str1);
        if (net_client_post_json("/api/device/tasks/start", body, 5000, http_buf, buf_cap, &st)) {
            do_sync_once(http_buf, buf_cap);
        } else {
            app_state_set_notice("Không bắt đầu được nhiệm vụ!", 2500);
        }
        break;
    }
    case CMD_FINISH_RUN: {
        int rid = cmd.int_arg;
        if (rid <= 0) break;
        play_chime_now(MISSION_CHIME_BELL);
        char path[64];
        snprintf(path, sizeof(path), "/api/device/tasks/%d/finish", rid);
        if (!net_client_post_json(path, "{}", 4500, http_buf, buf_cap, &st)) {
            s_pending_finish_run_id = rid;
        }
        do_sync_once(http_buf, buf_cap);
        break;
    }
    case CMD_CANCEL_RUN: {
        int rid = cmd.int_arg;
        if (rid <= 0) break;
        char path[64];
        snprintf(path, sizeof(path), "/api/device/tasks/%d/approve", rid);
        net_client_post_json(path, "{\"outcome\":\"cancel\",\"note\":\"Hủy trên máy\"}",
                             4500, http_buf, buf_cap, &st);
        app_state_set_active_run(nullptr);
        app_state_set_mode(APP_MODE_IDLE);
        do_sync_once(http_buf, buf_cap);
        break;
    }
    case CMD_APPROVE_RUN: {
        int rid = cmd.int_arg;
        if (rid <= 0) break;
        char path[64];
        snprintf(path, sizeof(path), "/api/device/tasks/%d/approve", rid);
        char body[128];
        snprintf(body, sizeof(body), "{\"outcome\":\"%s\"}", cmd.str1);
        if (net_client_post_json(path, body, 5000, http_buf, buf_cap, &st)) {
            cJSON *root = cJSON_Parse(http_buf);
            if (root && cJSON_IsObject(root)) {
                const cJSON *jw = cJSON_GetObjectItemCaseSensitive(root, "wallet");
                const cJSON *jr = cJSON_GetObjectItemCaseSensitive(root, "run");
                if (cJSON_IsObject(jw)) {
                    wallet_state_t w = {};
                    parse_wallet_json(jw, nullptr, &w);
                    app_state_set_wallet(&w);
                }
                if (cJSON_IsObject(jr) && strcmp(cmd.str1, "cancel") != 0) {
                    const cJSON *r_id = cJSON_GetObjectItemCaseSensitive(jr, "id");
                    const cJSON *r_tn = cJSON_GetObjectItemCaseSensitive(jr, "task_name");
                    const cJSON *r_cd = cJSON_GetObjectItemCaseSensitive(jr, "carrots_delta");
                    const cJSON *r_sb = cJSON_GetObjectItemCaseSensitive(jr, "streak_bonus");
                    int approved_id = cJSON_IsNumber(r_id) ? r_id->valueint : rid;
                    s_last_seen_result_id = approved_id;
                    save_last_result_id_nvs(approved_id);
                    trigger_result_screen(
                        approved_id,
                        strcmp(cmd.str1, "good") == 0,
                        false,
                        cJSON_IsString(r_tn) ? r_tn->valuestring : "",
                        cJSON_IsNumber(r_cd) ? r_cd->valueint : 0,
                        cJSON_IsNumber(r_sb) ? r_sb->valueint : 0,
                        "");
                } else {
                    app_state_set_mode(APP_MODE_IDLE);
                }
            }
            cJSON_Delete(root);
            do_sync_once(http_buf, buf_cap);
        } else {
            app_state_set_notice("Không gửi được kết quả duyệt!", 2500);
        }
        break;
    }
    case CMD_ADJUST_WALLET: {
        char body[128];
        snprintf(body, sizeof(body), "{\"delta\":%d,\"note\":\"Chỉnh tay trên máy\"}", cmd.int_arg);
        if (net_client_post_json("/api/device/wallet/adjust", body, 4500, http_buf, buf_cap, &st)) {
            cJSON *root = cJSON_Parse(http_buf);
            if (root && cJSON_IsObject(root)) {
                wallet_state_t w = {};
                parse_wallet_json(root, nullptr, &w);
                app_state_set_wallet(&w);
            }
            cJSON_Delete(root);
            char msg[48];
            snprintf(msg, sizeof(msg), cmd.int_arg > 0 ? "+%d cà rốt!" : "%d cà rốt!", cmd.int_arg);
            app_state_set_notice(msg, 2200);
        } else {
            app_state_set_notice("Không cập nhật được ví!", 2500);
        }
        break;
    }
    case CMD_COMMIT_TURN: {
        cJSON *req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "story_id", cmd.str1);
        cJSON_AddStringToObject(req, "story_title", cmd.str2);
        cJSON_AddStringToObject(req, "reason", cmd.bool_arg ? "switch" : "turn");
        char *body = cJSON_PrintUnformatted(req);
        cJSON_Delete(req);
        if (!body) break;
        bool ok = net_client_post_json("/api/device/listening/commit", body, 4500, http_buf, buf_cap, &st);
        cJSON_free(body);
        if (ok) {
            cJSON *root = cJSON_Parse(http_buf);
            if (root && cJSON_IsObject(root)) {
                const cJSON *jw = cJSON_GetObjectItemCaseSensitive(root, "wallet");
                const cJSON *ja = cJSON_GetObjectItemCaseSensitive(root, "allowed");
                if (cJSON_IsObject(jw)) {
                    wallet_state_t w = {};
                    parse_wallet_json(jw, nullptr, &w);
                    app_state_set_wallet(&w);
                }
                if (cJSON_IsBool(ja) && !cJSON_IsTrue(ja)) {
                    audio_player_stop_sync();
                    app_state_set_mode(APP_MODE_NO_CARROTS);
                    play_chime_now(MISSION_CHIME_ENCOURAGE);
                }
            }
            cJSON_Delete(root);
        }
        break;
    }
    case CMD_COMPLETE_STORY: {
        cJSON *req = cJSON_CreateObject();
        cJSON_AddStringToObject(req, "story_id", cmd.str1);
        cJSON_AddStringToObject(req, "story_title", cmd.str2);
        char *body = cJSON_PrintUnformatted(req);
        cJSON_Delete(req);
        if (!body) break;
        bool ok = net_client_post_json("/api/device/listening/complete", body, 4500, http_buf, buf_cap, &st);
        cJSON_free(body);
        if (ok) {
            cJSON *root = cJSON_Parse(http_buf);
            if (root && cJSON_IsObject(root)) {
                const cJSON *jw = cJSON_GetObjectItemCaseSensitive(root, "wallet");
                const cJSON *jconv = cJSON_GetObjectItemCaseSensitive(root, "carrot_converted");
                wallet_state_t w = {};
                if (cJSON_IsObject(jw)) {
                    parse_wallet_json(jw, nullptr, &w);
                    app_state_set_wallet(&w);
                }
                if (cJSON_IsTrue(jconv)) {
                    trigger_result_screen(0, true, true, "Nghe trọn truyện", 1, 0,
                                          "Đủ sao đổi +1 cà rốt!");
                } else {
                    char msg[64];
                    snprintf(msg, sizeof(msg), "Nghe trọn truyện! +1 sao (%d/%d)",
                             w.stars, w.stars_per_carrot);
                    app_state_set_notice(msg, 3500);
                    play_chime_now(MISSION_CHIME_BELL);
                }
            }
            cJSON_Delete(root);
        }
        break;
    }
    case CMD_PLAY_CHIME:
        play_chime_now((mission_chime_t)cmd.int_arg);
        break;
    }
}

void mission_sync_task(void *)
{
    constexpr size_t kBufCap = 4096;
    auto *http_buf = (char *)heap_caps_malloc(kBufCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!http_buf) {
        ESP_LOGE(TAG, "PSRAM OOM for mission_sync HTTP buffer");
        vTaskDelete(nullptr);
        return;
    }

    auto *snap = (app_state_snapshot_t *)heap_caps_malloc(
        sizeof(app_state_snapshot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!snap) {
        heap_caps_free(http_buf);
        ESP_LOGE(TAG, "PSRAM OOM for mission_sync snapshot");
        vTaskDelete(nullptr);
        return;
    }

    int64_t last_sync_us = 0;
    int64_t last_tick_us = 0;

    while (true) {
        /* Compute adaptive sync interval and event-driven queue wait:
         * - Fast 5 s when an active task, pending approval, parent UI, story, or offline retry needs it.
         * - 45 s when awake idle; 60 s when dimmed on battery.
         * - Avoid waking every 250 ms when no countdown or result banner is ticking! */
        app_state_get(snap);
        app_mode_t cur_mode = snap->mode;
        bool has_active_run = snap->active_run.active;
        bool has_pending_run = snap->pending_run.pending;
        power_mode_t pwr_mode = snap->power.mode;

        bool fast_sync = has_active_run || has_pending_run ||
                         !snap->backend_ok ||
                         cur_mode == APP_MODE_TASK_ACTIVE ||
                         cur_mode == APP_MODE_TASK_PENDING ||
                         cur_mode == APP_MODE_PARENT_HOME ||
                         cur_mode == APP_MODE_PLAYING ||
                         cur_mode == APP_MODE_TASK_RESULT;
        int64_t sync_interval_us = fast_sync
                                       ? 5000000LL
                                       : ((pwr_mode == POWER_MODE_DIM) ? 60000000LL : 45000000LL);

        int64_t now_pre = esp_timer_get_time();
        int64_t wait_ms = 10000;
        if (has_active_run || cur_mode == APP_MODE_TASK_RESULT) {
            wait_ms = 1000;
        } else if (net_client_is_wifi_ready()) {
            int64_t rem_us = (last_sync_us + sync_interval_us) - now_pre;
            if (rem_us <= 0) {
                wait_ms = 0;
            } else {
                wait_ms = rem_us / 1000LL;
                if (wait_ms > 15000) wait_ms = 15000;
            }
        } else {
            wait_ms = 5000;
        }

        MissionCmd cmd = {};
        if (xQueueReceive(s_cmd_q, &cmd, wait_ms > 0 ? pdMS_TO_TICKS((uint32_t)wait_ms) : 0) == pdTRUE) {
            handle_cmd(cmd, http_buf, kBufCap);
        }

        int64_t now = esp_timer_get_time();
        if (now - last_tick_us >= 1000000LL) {
            last_tick_us = now;
            tick_local_countdown(http_buf, kBufCap);
        }

        if (net_client_is_wifi_ready() && (last_sync_us == 0 || (now - last_sync_us >= sync_interval_us))) {
            last_sync_us = now;
            do_sync_once(http_buf, kBufCap);
        }
    }
}

void enqueue_cmd(const MissionCmd &cmd)
{
    if (s_cmd_q) {
        xQueueSend(s_cmd_q, &cmd, 0);
    }
}

} // namespace

void mission_mgr_start(void)
{
    load_last_result_id_nvs();
    s_cmd_q = xQueueCreate(12, sizeof(MissionCmd));
    xTaskCreatePinnedToCore(mission_sync_task, "mission_sync", 8192, nullptr, 4, nullptr, 1);
    ESP_LOGI(TAG, "Mission manager started (last_res_id=%d)", s_last_seen_result_id);
}

void mission_mgr_start_task(const char *task_id)
{
    if (!task_id || !task_id[0]) return;
    MissionCmd c = {};
    c.type = CMD_START_TASK;
    utf8_copy(c.str1, sizeof(c.str1), task_id);
    enqueue_cmd(c);
}

void mission_mgr_finish_active_task(void)
{
    auto *snap = (app_state_snapshot_t *)heap_caps_malloc(
        sizeof(app_state_snapshot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!snap) return;
    app_state_get(snap);
    int rid = snap->active_run.active ? snap->active_run.id : 0;
    mission_run_state_t pend = snap->active_run;
    heap_caps_free(snap);

    if (rid <= 0) return;
    pend.active = false;
    pend.pending = true;
    pend.remaining_sec = 0;
    app_state_set_active_run(nullptr);
    app_state_set_pending_run(&pend);
    app_state_set_mode(APP_MODE_TASK_PENDING);

    MissionCmd c = {};
    c.type = CMD_FINISH_RUN;
    c.int_arg = rid;
    enqueue_cmd(c);
}

void mission_mgr_cancel_active_task(void)
{
    auto *snap = (app_state_snapshot_t *)heap_caps_malloc(
        sizeof(app_state_snapshot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!snap) return;
    app_state_get(snap);
    int rid = snap->active_run.active ? snap->active_run.id : 0;
    heap_caps_free(snap);
    if (rid <= 0) return;

    MissionCmd c = {};
    c.type = CMD_CANCEL_RUN;
    c.int_arg = rid;
    enqueue_cmd(c);
}

void mission_mgr_approve_pending(const char *outcome)
{
    if (!outcome || !outcome[0]) return;
    auto *snap = (app_state_snapshot_t *)heap_caps_malloc(
        sizeof(app_state_snapshot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!snap) return;
    app_state_get(snap);
    int rid = snap->pending_run.pending ? snap->pending_run.id : (snap->active_run.active ? snap->active_run.id : 0);
    heap_caps_free(snap);
    if (rid <= 0) return;

    MissionCmd c = {};
    c.type = CMD_APPROVE_RUN;
    c.int_arg = rid;
    utf8_copy(c.str1, sizeof(c.str1), outcome);
    enqueue_cmd(c);
}

void mission_mgr_adjust_wallet(int delta)
{
    if (delta == 0) return;
    MissionCmd c = {};
    c.type = CMD_ADJUST_WALLET;
    c.int_arg = delta;
    enqueue_cmd(c);
}

void mission_mgr_commit_turn(const char *story_id, const char *story_title, bool is_switch)
{
    MissionCmd c = {};
    c.type = CMD_COMMIT_TURN;
    c.bool_arg = is_switch;
    utf8_copy(c.str1, sizeof(c.str1), story_id ? story_id : "");
    utf8_copy(c.str2, sizeof(c.str2), story_title ? story_title : "");
    enqueue_cmd(c);
}

void mission_mgr_complete_story(const char *story_id, const char *story_title)
{
    MissionCmd c = {};
    c.type = CMD_COMPLETE_STORY;
    utf8_copy(c.str1, sizeof(c.str1), story_id ? story_id : "");
    utf8_copy(c.str2, sizeof(c.str2), story_title ? story_title : "");
    enqueue_cmd(c);
}

void mission_mgr_play_chime(mission_chime_t kind)
{
    MissionCmd c = {};
    c.type = CMD_PLAY_CHIME;
    c.int_arg = (int)kind;
    enqueue_cmd(c);
}

bool mission_mgr_can_start_story_from_idle(void)
{
    wallet_state_t w;
    app_state_get_wallet(&w);
    if (w.synced_once && !w.can_listen) {
        app_state_set_mode(APP_MODE_NO_CARROTS);
        mission_mgr_play_chime(MISSION_CHIME_ENCOURAGE);
        return false;
    }
    return true;
}

static void mission_mgr_request_story_switch_internal(void);

/* Direction of the pending story switch: false = next (backend), true = previous (local replay). */
static volatile bool s_switch_to_prev = false;

static void trigger_story_switch(bool free_preview)
{
    if (s_switch_to_prev) voice_vad_trigger_prev_story_ex(free_preview);
    else voice_vad_trigger_next_story_ex(free_preview);
}

void mission_mgr_request_prev_story(void)
{
    s_switch_to_prev = voice_vad_has_prev_story();
    mission_mgr_request_story_switch_internal();
}

void mission_mgr_request_next_story(void)
{
    s_switch_to_prev = false;
    mission_mgr_request_story_switch_internal();
}

static void mission_mgr_request_story_switch_internal(void)
{
    device_config_t cfg;
    app_state_get_config(&cfg);
    story_turn_state_t st;
    app_state_get_story_turn(&st);
    wallet_state_t w;
    app_state_get_wallet(&w);

    int elapsed_sec = (int)(st.elapsed_play_ms / 1000LL);
    int free_sec = cfg.preview_free_sec > 0 ? cfg.preview_free_sec : 30;
    int max_prev = cfg.max_previews_per_turn >= 0 ? cfg.max_previews_per_turn : 3;

    /* Rule 1: First 30s is free preview, up to 3 free switches per turn */
    if (elapsed_sec < free_sec && st.previews_used < max_prev) {
        app_state_inc_story_preview();
        char msg[64];
        snprintf(msg, sizeof(msg), "Nghe thử miễn phí (%d/%d)", st.previews_used + 1, max_prev);
        app_state_set_notice(msg, 2200);
        trigger_story_switch(true);
        return;
    }

    /* Rule 2: Past 30s (or preview quota used) -> pause and ask child to confirm spending 1 carrot */
    audio_player_pause();
    if (!w.can_listen) {
        if (strcmp(w.blocked_reason, "daily_cap") == 0) {
            app_state_set_notice("Hôm nay bé nghe đủ lượt rồi! Nghe tiếp truyện này nha", 3500);
        } else {
            app_state_set_notice("Hết cà rốt để đổi! Nghe tiếp truyện này nha", 3500);
        }
        audio_player_resume();
        return;
    }

    app_state_set_switch_confirm(true);
}

void mission_mgr_confirm_switch_yes(void)
{
    app_state_set_switch_confirm(false);
    /* Commit 1 carrot for the new turn, reset preview window for the new story */
    app_state_reset_story_turn(true);
    mission_mgr_commit_turn("", "Đổi truyện khác", true);
    /* Pass free_preview=true to /api/story/next since we just paid the turn atomically */
    trigger_story_switch(true);
}

void mission_mgr_confirm_switch_no(void)
{
    app_state_set_switch_confirm(false);
    audio_player_resume();
}
