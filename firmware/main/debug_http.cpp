/* SPDX-License-Identifier: Apache-2.0
 * Token-authenticated device HTTP debug endpoints:
 *   GET  /debug/display         -> JSON display/touch wake diagnostics + battery/power status
 *   POST /debug/sleep-test?sec= -> Trigger a timed Light Sleep cycle (5..60 s) for verification
 */
#include "debug_http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_state.h"
#include "audio_player.h"
#include "bsp/esp-bsp.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "ota_updater.h"
#include "power_mgr.h"
#include "sdkconfig.h"
#include "voice_vad.h"

static const char *TAG = "debug_http";

namespace {

httpd_handle_t s_server = nullptr;

bool check_device_token(httpd_req_t *req)
{
    const char *expected = CONFIG_STORY_PAL_DEVICE_TOKEN;
    size_t exp_len = strlen(expected);
    if (exp_len == 0) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"device_token_unset\"}");
        return false;
    }

    char got[128] = {};
    size_t hdr_len = httpd_req_get_hdr_value_len(req, "X-Device-Token");
    if (hdr_len == 0 || hdr_len >= sizeof(got) ||
        httpd_req_get_hdr_value_str(req, "X-Device-Token", got, sizeof(got)) != ESP_OK) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"unauthorized\"}");
        return false;
    }

    unsigned char diff = (hdr_len != exp_len) ? 1 : 0;
    size_t cmp_len = hdr_len < exp_len ? hdr_len : exp_len;
    for (size_t i = 0; i < cmp_len; ++i) {
        diff |= (unsigned char)(got[i] ^ expected[i]);
    }
    if (diff != 0) {
        httpd_resp_set_status(req, "401 Unauthorized");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"unauthorized\"}");
        return false;
    }
    return true;
}

esp_err_t handle_debug_display(httpd_req_t *req)
{
    if (!check_device_token(req)) return ESP_OK;

    bsp_display_wake_diag_t diag = {};
    bsp_display_get_wake_diag(&diag);

    battery_state_t bat = {};
    app_state_get_battery(&bat);
    device_config_t cfg = {};
    app_state_get_config(&cfg);
    power_state_t pwr = {};
    app_state_get_power(&pwr);
    app_mode_t mode = app_state_get_mode();
    voice_debug_test_result_t vt = {};
    voice_vad_get_debug_test_result(&vt);
    char play_err[32] = {};
    audio_player_get_last_error(play_err, sizeof(play_err));
    unsigned free_int_kb = (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    unsigned largest_int_kb = (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024);
    power_boot_diag_t bdiag = {};
    power_mgr_get_boot_diag(&bdiag);

    char buf[1536];
    snprintf(
        buf, sizeof(buf),
        "{\"ok\":true,\"fw\":\"%s\",\"wake_count\":%lu,\"last_wake_ok\":%s,"
        "\"panel_id\":\"%02X:%02X:%02X:%02X\",\"panel_id_ok\":%s,"
        "\"panel_reinit_ok\":%s,\"lv_recover_ok\":%s,\"flush_ok\":%s,"
        "\"backlight_ok\":%s,\"touch_ok\":%s,\"touch_id\":\"0x%02X\","
        "\"rotation_deg\":%d,\"brightness\":%d,\"power_mode\":\"%s\","
        "\"mode\":\"%s\",\"bat_pct\":%d,\"bat_mv\":%d,\"bat_ma\":%d,"
        "\"bat_rem_mah\":%d,\"bat_fcc_mah\":%d,\"bat_design_mah\":%d,"
        "\"bat_cfg_mah\":%d,\"bat_tte_min\":%d,\"bat_ttf_min\":%d,"
        "\"wifi_ps\":%d,\"low_fps\":%s,\"last_sleep_avg_ma\":%d,"
        "\"free_int_kb\":%u,\"largest_int_kb\":%u,"
        "\"boot\":{\"reset_reason\":\"%s\",\"wake_cause\":\"%s\",\"rtc_valid\":%s,"
        "\"prev_state\":\"%s\",\"prev_wake_mask\":\"0x%02lX\",\"last_wake_mask\":\"0x%02lX\","
        "\"boot_count\":%lu,\"sleep_seq\":%lu,\"timer_checks\":%lu,\"summary\":\"%s\"},"
        "\"play_active\":%s,\"first_audio\":%s,\"play_err\":\"%s\","
        "\"voice_test\":{\"ran\":%s,\"ok\":%s,\"mic\":%d,\"post_ms\":%d,\"prep_ms\":%d,\"action\":\"%s\",\"turn\":\"%s\",\"err\":\"%s\"}}",
        STORY_PAL_APP_VERSION,
        (unsigned long)diag.wake_count,
        diag.last_wake_ok ? "true" : "false",
        diag.panel_id[0], diag.panel_id[1], diag.panel_id[2], diag.panel_id[3],
        diag.panel_id_ok ? "true" : "false",
        diag.panel_reinit_ok ? "true" : "false",
        diag.lv_recover_ok ? "true" : "false",
        diag.flush_ok ? "true" : "false",
        diag.backlight_ok ? "true" : "false",
        diag.touch_ok ? "true" : "false",
        (unsigned)diag.touch_chip_id,
        diag.rotation_deg,
        diag.brightness_pct,
        power_mode_name(pwr.mode),
        app_mode_name(mode),
        bat.percent,
        bat.voltage_mv,
        bat.average_current_ma,
        bat.remaining_mah,
        bat.full_mah,
        bat.design_mah,
        cfg.battery_capacity_mah,
        bat.time_to_empty_min,
        bat.time_to_full_min,
        pwr.wifi_ps_level,
        pwr.low_fps_idle ? "true" : "false",
        pwr.last_sleep_avg_ma,
        free_int_kb,
        largest_int_kb,
        bdiag.reset_reason,
        bdiag.wake_cause,
        bdiag.rtc_bc_valid ? "true" : "false",
        bdiag.prev_state,
        (unsigned long)bdiag.prev_wake_mask,
        (unsigned long)bdiag.last_wake_mask,
        (unsigned long)bdiag.boot_count,
        (unsigned long)bdiag.sleep_seq,
        (unsigned long)bdiag.timer_checks,
        bdiag.boot_summary,
        audio_player_is_active() ? "true" : "false",
        audio_player_first_audio_us() > 0 ? "true" : "false",
        play_err,
        vt.ran ? "true" : "false",
        vt.ok ? "true" : "false",
        vt.mic_samples,
        vt.post_ms,
        vt.prep_ms,
        vt.action,
        vt.turn_id,
        vt.err);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, buf);
    return ESP_OK;
}

esp_err_t handle_debug_sleep_test(httpd_req_t *req)
{
    if (!check_device_token(req)) return ESP_OK;

    int sec = 10;
    bool deep_mode = false;
    bool force_dim = false;
    bool test_double = false;
    char query[128] = {};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char val[16] = {};
        if (httpd_query_key_value(query, "sec", val, sizeof(val)) == ESP_OK) {
            int parsed = atoi(val);
            if (parsed >= 5 && parsed <= 60) sec = parsed;
        }
        if (httpd_query_key_value(query, "mode", val, sizeof(val)) == ESP_OK &&
            strcmp(val, "deep") == 0) {
            deep_mode = true;
        }
        if (httpd_query_key_value(query, "dim", val, sizeof(val)) == ESP_OK &&
            val[0] == '1') {
            force_dim = true;
        }
        if (httpd_query_key_value(query, "double", val, sizeof(val)) == ESP_OK &&
            val[0] == '1') {
            test_double = true;
        }
    }

    bool second_rejected = false;
    if (!power_mgr_request_sleep_test_ex(sec, deep_mode, force_dim,
                                         test_double ? &second_rejected : nullptr)) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"device_busy\"}");
        return ESP_OK;
    }

    char buf[160];
    snprintf(buf, sizeof(buf),
             "{\"ok\":true,\"mode\":\"%s\",\"sleep_sec\":%d,\"force_dim\":%s,\"double_tested\":%s,\"second_rejected\":%s}",
             deep_mode ? "deep" : "light", sec,
             force_dim ? "true" : "false",
             test_double ? "true" : "false",
             second_rejected ? "true" : "false");
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, buf);
    ESP_LOGI(TAG, "Scheduled %ds %s Sleep self-test via /debug/sleep-test (dim=%d double=%d rej=%d)",
             sec, deep_mode ? "Deep" : "Light", force_dim ? 1 : 0,
             test_double ? 1 : 0, second_rejected ? 1 : 0);
    return ESP_OK;
}

esp_err_t handle_debug_pm(httpd_req_t *req)
{
    if (!check_device_token(req)) return ESP_OK;
    power_mgr_acquire_active();
    constexpr size_t kCap = 2048;
    char *buf = (char *)heap_caps_malloc(kCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        power_mgr_release_active();
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "oom\n");
        return ESP_OK;
    }
    power_mgr_format_pm_report(buf, kCap);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, buf);
    heap_caps_free(buf);
    power_mgr_release_active();
    return ESP_OK;
}

esp_err_t handle_debug_ota_check(httpd_req_t *req)
{
    if (!check_device_token(req)) return ESP_OK;
    ota_updater_check_now();
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"ota_check\":\"triggered\"}");
    return ESP_OK;
}

esp_err_t handle_debug_voice_test(httpd_req_t *req)
{
    if (!check_device_token(req)) return ESP_OK;
    if (!voice_vad_trigger_debug_test()) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"device_busy\"}");
        return ESP_OK;
    }
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"voice_test\":\"started\"}");
    return ESP_OK;
}

esp_err_t handle_debug_play_test(httpd_req_t *req)
{
    if (!check_device_token(req)) return ESP_OK;
    char query[256] = {};
    char id_val[64] = {};
    char tts_val[128] = {};
    char stop_val[8] = {};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "id", id_val, sizeof(id_val));
        httpd_query_key_value(query, "tts", tts_val, sizeof(tts_val));
        httpd_query_key_value(query, "stop", stop_val, sizeof(stop_val));
    }
    if (stop_val[0] == '1') {
        audio_player_stop_async();
        app_state_set_mode(APP_MODE_IDLE);
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":true,\"action\":\"stopped\"}");
        return ESP_OK;
    }
    if (!id_val[0] && !tts_val[0]) {
        utf8_copy(id_val, sizeof(id_val), "yt_YFa5q-AeHm8");
    }
    char story_url[128] = {};
    if (id_val[0]) {
        snprintf(story_url, sizeof(story_url), "/api/audio/%s.mp3", id_val);
    }
    audio_player_play_sequence(tts_val, id_val, story_url, id_val[0] ? id_val : "TTS Test", false);
    char resp[320];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"story_url\":\"%s\",\"tts_url\":\"%s\"}", story_url, tts_val);
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, resp);
    ESP_LOGI(TAG, "Triggered /debug/play-test story=%s tts=%s", story_url, tts_val);
    return ESP_OK;
}

} // namespace

void debug_http_start(void)
{
    if (s_server) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.max_uri_handlers = 8;
    cfg.stack_size = 6144;
    cfg.lru_purge_enable = true;

    if (httpd_start(&s_server, &cfg) != ESP_OK) {
        ESP_LOGW(TAG, "httpd_start failed");
        s_server = nullptr;
        return;
    }

    httpd_uri_t u_disp = {};
    u_disp.uri = "/debug/display";
    u_disp.method = HTTP_GET;
    u_disp.handler = handle_debug_display;
    httpd_register_uri_handler(s_server, &u_disp);

    httpd_uri_t u_sleep = {};
    u_sleep.uri = "/debug/sleep-test";
    u_sleep.method = HTTP_POST;
    u_sleep.handler = handle_debug_sleep_test;
    httpd_register_uri_handler(s_server, &u_sleep);

    httpd_uri_t u_pm = {};
    u_pm.uri = "/debug/pm";
    u_pm.method = HTTP_GET;
    u_pm.handler = handle_debug_pm;
    httpd_register_uri_handler(s_server, &u_pm);

    httpd_uri_t u_ota = {};
    u_ota.uri = "/debug/ota-check";
    u_ota.method = HTTP_POST;
    u_ota.handler = handle_debug_ota_check;
    httpd_register_uri_handler(s_server, &u_ota);

    httpd_uri_t u_voice = {};
    u_voice.uri = "/debug/voice-test";
    u_voice.method = HTTP_POST;
    u_voice.handler = handle_debug_voice_test;
    httpd_register_uri_handler(s_server, &u_voice);

    httpd_uri_t u_play = {};
    u_play.uri = "/debug/play-test";
    u_play.method = HTTP_POST;
    u_play.handler = handle_debug_play_test;
    httpd_register_uri_handler(s_server, &u_play);

    ESP_LOGI(TAG, "Debug HTTP server listening on :80 (/debug/display, /debug/pm, /debug/sleep-test, /debug/ota-check, /debug/voice-test, /debug/play-test)");
}

void debug_http_stop(void)
{
    if (!s_server) return;
    httpd_stop(s_server);
    s_server = nullptr;
}
