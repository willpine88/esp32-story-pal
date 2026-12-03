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
#include "bsp/esp-bsp.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "power_mgr.h"
#include "sdkconfig.h"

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

    char buf[768];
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
        "\"last_sleep_avg_ma\":%d}",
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
        pwr.last_sleep_avg_ma);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, buf);
    return ESP_OK;
}

esp_err_t handle_debug_sleep_test(httpd_req_t *req)
{
    if (!check_device_token(req)) return ESP_OK;

    int sec = 10;
    char query[64] = {};
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char val[16] = {};
        if (httpd_query_key_value(query, "sec", val, sizeof(val)) == ESP_OK) {
            int parsed = atoi(val);
            if (parsed >= 5 && parsed <= 60) sec = parsed;
        }
    }

    if (!power_mgr_request_sleep_test(sec)) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"device_busy\"}");
        return ESP_OK;
    }

    char buf[96];
    snprintf(buf, sizeof(buf), "{\"ok\":true,\"sleep_sec\":%d}", sec);
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, buf);
    ESP_LOGI(TAG, "Scheduled %ds Light Sleep self-test via /debug/sleep-test", sec);
    return ESP_OK;
}

} // namespace

void debug_http_start(void)
{
    if (s_server) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 80;
    cfg.max_uri_handlers = 4;
    cfg.stack_size = 4096;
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

    ESP_LOGI(TAG, "Debug HTTP server listening on :80 (/debug/display, /debug/sleep-test)");
}

void debug_http_stop(void)
{
    if (!s_server) return;
    httpd_stop(s_server);
    s_server = nullptr;
}
