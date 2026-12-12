/* SPDX-License-Identifier: Apache-2.0
 * Wi-Fi STA + mDNS (story-pal.local) + Backend HTTP Client with dev.local -> fallback IP. */
#include "net_client.h"

#include <atomic>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "app_state.h"
#include "cJSON.h"
#include "debug_http.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "mdns.h"
#include "power_mgr.h"
#include "sdkconfig.h"
#include "time_of_day.h"

static const char *TAG = "net_client";

namespace {

SemaphoreHandle_t s_host_lock = nullptr;
char s_resolved_host[64] = CONFIG_STORY_PAL_SERVER_FALLBACK_IP;
char s_resolved_label[64] = CONFIG_STORY_PAL_SERVER_HOST;
volatile bool s_wifi_up = false;
volatile bool s_suspended_for_sleep = false;
bool s_ota_marked_valid = false;
esp_netif_t *s_netif = nullptr;
TaskHandle_t s_net_sync_task = nullptr;

/* Last associated AP: lets a light-sleep wake reconnect on the known channel/BSSID
 * without a full all-channel scan (saves ~1-2 s before the first voice upload). */
uint8_t s_ap_bssid[6] = {};
uint8_t s_ap_channel = 0;
bool s_ap_known = false;
volatile bool s_fast_reconnect_cfg = false;

/* Warm keep-alive HTTP connection opened at listen start (while the child speaks)
 * and reused by the voice POST, so the upload never pays ARP/TCP/AP-PS warm-up. */
SemaphoreHandle_t s_voice_lock = nullptr;
esp_http_client_handle_t s_voice_client = nullptr;
int64_t s_voice_client_ready_us = 0;
std::atomic<bool> s_voice_prep_running{false};
int s_voice_prep_ms = -1;

struct HttpBuf {
    char *data;
    size_t len;
    size_t cap;
};

esp_err_t http_buf_event_handler(esp_http_client_event_t *evt)
{
    auto *hb = (HttpBuf *)evt->user_data;
    if (!hb) return ESP_OK;
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value) {
        if (strcasecmp(evt->header_key, "Date") == 0) {
            time_of_day_sync_from_http_date(evt->header_value);
        }
    } else if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        size_t avail = hb->cap > hb->len + 1 ? hb->cap - hb->len - 1 : 0;
        size_t take = (size_t)evt->data_len < avail ? (size_t)evt->data_len : avail;
        if (take > 0) {
            memcpy(hb->data + hb->len, evt->data, take);
            hb->len += take;
            hb->data[hb->len] = '\0';
        }
    }
    return ESP_OK;
}

void set_active_host(const char *ip_or_host, const char *display_label, bool ok)
{
    if (s_host_lock) {
        xSemaphoreTake(s_host_lock, portMAX_DELAY);
        utf8_copy(s_resolved_host, sizeof(s_resolved_host), ip_or_host);
        utf8_copy(s_resolved_label, sizeof(s_resolved_label), display_label);
        xSemaphoreGive(s_host_lock);
    }
    app_state_set_backend(display_label, ok);
}

/* Resolve dev.local via mDNS; fall back to CONFIG_STORY_PAL_SERVER_FALLBACK_IP if mDNS misses. */
void resolve_backend_host(void)
{
    const char *cfg_host = CONFIG_STORY_PAL_SERVER_HOST;
    size_t hlen = strlen(cfg_host);
    if (hlen > 6 && strcmp(cfg_host + hlen - 6, ".local") == 0) {
        char mdns_name[48];
        size_t base_len = hlen - 6;
        if (base_len >= sizeof(mdns_name)) base_len = sizeof(mdns_name) - 1;
        memcpy(mdns_name, cfg_host, base_len);
        mdns_name[base_len] = '\0';

        esp_ip4_addr_t addr = {};
        esp_err_t err = mdns_query_a(mdns_name, 1800, &addr);
        if (err == ESP_OK && addr.addr != 0) {
            char ip_buf[20];
            snprintf(ip_buf, sizeof(ip_buf), IPSTR, IP2STR(&addr));
            ESP_LOGI(TAG, "mDNS resolved %s -> %s", cfg_host, ip_buf);
            char label[64];
            snprintf(label, sizeof(label), "%s (%s)", cfg_host, ip_buf);
            set_active_host(ip_buf, label, false);
            return;
        }
        ESP_LOGW(TAG, "mDNS query %s missed (%s), using fallback %s",
                 cfg_host, esp_err_to_name(err), CONFIG_STORY_PAL_SERVER_FALLBACK_IP);
        set_active_host(CONFIG_STORY_PAL_SERVER_FALLBACK_IP,
                        CONFIG_STORY_PAL_SERVER_FALLBACK_IP, false);
    } else {
        set_active_host(cfg_host, cfg_host, false);
    }
}

void maybe_mark_ota_valid(void)
{
    if (s_ota_marked_valid) return;
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state = ESP_OTA_IMG_UNDEFINED;
    if (running && esp_ota_get_state_partition(running, &ota_state) == ESP_OK) {
        ESP_LOGI(TAG, "running partition=%s ota_state=%d", running->label, (int)ota_state);
    }
    esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
    if (err == ESP_OK) {
        s_ota_marked_valid = true;
        app_state_mark_ota_valid_flag(true);
        ESP_LOGI(TAG, "esp_ota_mark_app_valid_cancel_rollback() succeeded!");
    } else {
        ESP_LOGW(TAG, "esp_ota_mark_app_valid_cancel_rollback returned %s", esp_err_to_name(err));
    }
}

void restore_full_scan_config(void)
{
    wifi_config_t sta = {};
    if (esp_wifi_get_config(WIFI_IF_STA, &sta) != ESP_OK) return;
    sta.sta.bssid_set = false;
    sta.sta.channel = 0;
    sta.sta.scan_method = WIFI_FAST_SCAN;
    esp_wifi_set_config(WIFI_IF_STA, &sta);
    s_fast_reconnect_cfg = false;
}

void apply_fast_reconnect_config(void)
{
    if (!s_ap_known) return;
    wifi_config_t sta = {};
    if (esp_wifi_get_config(WIFI_IF_STA, &sta) != ESP_OK) return;
    memcpy(sta.sta.bssid, s_ap_bssid, sizeof(s_ap_bssid));
    sta.sta.bssid_set = true;
    sta.sta.channel = s_ap_channel;
    sta.sta.scan_method = WIFI_FAST_SCAN;
    if (esp_wifi_set_config(WIFI_IF_STA, &sta) == ESP_OK) s_fast_reconnect_cfg = true;
}

void drop_voice_client_locked(void)
{
    if (s_voice_client) {
        esp_http_client_cleanup(s_voice_client);
        s_voice_client = nullptr;
    }
    s_voice_client_ready_us = 0;
}

void on_wifi_event(void *, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        auto *ev = (wifi_event_sta_disconnected_t *)data;
        s_wifi_up = false;
        if (s_fast_reconnect_cfg) {
            /* Pinned BSSID/channel failed (AP moved/rebooted): fall back to a normal full scan. */
            restore_full_scan_config();
        }
        app_state_set_wifi(false, "", 0);
        app_state_set_backend(CONFIG_STORY_PAL_SERVER_HOST, false);
        if (!s_suspended_for_sleep) {
            ESP_LOGW(TAG, "Wi-Fi disconnected (reason=%d), retrying", ev->reason);
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto *ev = (ip_event_got_ip_t *)data;
        char ip_buf[20];
        snprintf(ip_buf, sizeof(ip_buf), IPSTR, IP2STR(&ev->ip_info.ip));
        wifi_ap_record_t ap = {};
        int rssi = 0;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            rssi = ap.rssi;
            memcpy(s_ap_bssid, ap.bssid, sizeof(s_ap_bssid));
            s_ap_channel = ap.primary;
            s_ap_known = s_ap_channel != 0;
        }
        s_wifi_up = true;
        app_state_set_wifi(true, ip_buf, rssi);
        if (s_net_sync_task) xTaskNotifyGive(s_net_sync_task);
        ESP_LOGI(TAG, "Wi-Fi connected! IP=%s RSSI=%d dBm", ip_buf, rssi);
    }
}

void net_bootstrap_task(void *)
{
    bool resolved_once = false;
    bool reported_synced_time = false;
    while (true) {
        if (s_wifi_up && !s_suspended_for_sleep) {
            debug_http_start();
            wifi_ap_record_t ap = {};
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                auto *snap = (app_state_snapshot_t *)heap_caps_malloc(
                    sizeof(app_state_snapshot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (snap) {
                    app_state_get(snap);
                    app_state_set_wifi(true, snap->ip_str, ap.rssi);
                    heap_caps_free(snap);
                }
            }
            if (!resolved_once) {
                resolve_backend_host();
                resolved_once = true;
            }
            bool had_time = time_of_day_is_synced();
            bool cfg_ok = net_client_fetch_config();
            if (!cfg_ok) {
                /* Retry mDNS / fallback resolution if backend unreachable */
                resolve_backend_host();
                cfg_ok = net_client_fetch_config();
            }
            if (cfg_ok) {
                /* Start SNTP safely from net_sync task (never inside 2KB sys_evt callback). */
                time_of_day_start_sntp();
                if (!had_time && !reported_synced_time && time_of_day_is_synced()) {
                    reported_synced_time = true;
                    vTaskDelay(pdMS_TO_TICKS(2000));
                    continue;
                }
            }
            /* Once OTA is validated and config/time synced, mission_mgr already carries
             * config/rules + battery telemetry, so slow full /api/device/config refresh to 5 min. */
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS((s_ota_marked_valid && cfg_ok) ? 300000 : 4000));
        } else {
            resolved_once = false;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
        }
    }
}

bool http_get_json(const char *path, bool send_token, int timeout_ms, char *buf, size_t cap, int *status_out)
{
    char url[384];
    net_client_build_url(path, url, sizeof(url));

    HttpBuf hb = {buf, 0, cap};
    buf[0] = '\0';

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = timeout_ms;
    cfg.event_handler = http_buf_event_handler;
    cfg.user_data = &hb;
    cfg.buffer_size = 2048;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return false;
    if (send_token && CONFIG_STORY_PAL_DEVICE_TOKEN[0]) {
        esp_http_client_set_header(client, "X-Device-Token", CONFIG_STORY_PAL_DEVICE_TOKEN);
    }

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (status_out) *status_out = status;
    return err == ESP_OK && status == 200;
}

} // namespace

void net_client_start(void)
{
    s_host_lock = xSemaphoreCreateMutex();
    s_voice_lock = xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(err);

    s_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_netif, CONFIG_STORY_PAL_HOSTNAME);

    wifi_init_config_t wcfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wcfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi_event, nullptr));

    if (mdns_init() == ESP_OK) {
        mdns_hostname_set(CONFIG_STORY_PAL_HOSTNAME);
        mdns_instance_name_set("ESP32 Story Pal");
        ESP_LOGI(TAG, "mDNS started: %s.local", CONFIG_STORY_PAL_HOSTNAME);
    }

    if (!CONFIG_STORY_PAL_WIFI_SSID[0]) {
        ESP_LOGW(TAG, "No Wi-Fi SSID configured (set firmware/sdkconfig.secrets)");
        return;
    }

    wifi_config_t sta = {};
    strlcpy((char *)sta.sta.ssid, CONFIG_STORY_PAL_WIFI_SSID, sizeof(sta.sta.ssid));
    strlcpy((char *)sta.sta.password, CONFIG_STORY_PAL_WIFI_PASSWORD, sizeof(sta.sta.password));
    sta.sta.threshold.authmode = CONFIG_STORY_PAL_WIFI_PASSWORD[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    sta.sta.pmf_cfg.capable = true;
    /* Keep default AP DTIM (listen_interval=0) with WIFI_PS_MIN_MODEM + auto light sleep so
     * multi-segment TCP TX (voice WAV uploads) never drops ACKs on strict APs. */

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
    esp_wifi_set_ps(WIFI_PS_NONE); /* Low latency for voice POST & audio streaming */
    ESP_ERROR_CHECK(esp_wifi_start());

    xTaskCreatePinnedToCore(net_bootstrap_task, "net_sync", 8192, nullptr, 4, &s_net_sync_task, 1);
}

bool net_client_is_wifi_ready(void)
{
    return s_wifi_up && !s_suspended_for_sleep;
}

void net_client_suspend_for_sleep(void)
{
    s_suspended_for_sleep = true;
    s_wifi_up = false;
    if (s_voice_lock && xSemaphoreTake(s_voice_lock, pdMS_TO_TICKS(200)) == pdTRUE) {
        drop_voice_client_locked();
        xSemaphoreGive(s_voice_lock);
    }
    debug_http_stop();
    app_state_set_wifi(false, "", 0);
    app_state_set_backend(s_resolved_label, false);
    esp_wifi_stop();
}

void net_client_resume_from_sleep(void)
{
    s_suspended_for_sleep = false;
    /* Reconnect straight to the last AP and keep the radio fully awake (no DTIM listen
     * gaps) so the first tap-to-talk after wake uploads at full speed. */
    apply_fast_reconnect_config();
    esp_wifi_set_ps(WIFI_PS_NONE);
    esp_err_t err = esp_wifi_start();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "esp_wifi_start on wake returned %s", esp_err_to_name(err));
    }
}

bool net_client_set_wifi_ps(net_wifi_ps_mode_t mode)
{
    if (s_suspended_for_sleep) return false;
    /* Use WIFI_PS_MIN_MODEM (DTIM 1) for both MIN and MAX sleep levels: with esp_pm auto light
     * sleep enabled it achieves ~60 mA awake idle while keeping TCP uploads 100% reliable. */
    wifi_ps_type_t ps = (mode == NET_WIFI_PS_NONE) ? WIFI_PS_NONE : WIFI_PS_MIN_MODEM;
    return esp_wifi_set_ps(ps) == ESP_OK;
}

bool net_client_set_modem_sleep(bool enable)
{
    return net_client_set_wifi_ps(enable ? NET_WIFI_PS_MIN : NET_WIFI_PS_NONE);
}

bool net_client_post_power_event(const char *event, const char *power_mode,
                                 const char *reason, int sleep_duration_sec,
                                 int sleep_avg_ma)
{
    if (!net_client_is_wifi_ready() || !event || !event[0]) return false;
    battery_state_t bat;
    app_state_get_battery(&bat);
    char body[448];
    if (bat.valid && bat.present) {
        snprintf(body, sizeof(body),
                 "{\"event\":\"%s\",\"power_mode\":\"%s\",\"reason\":\"%s\",\"fw\":\"%s\","
                 "\"bat_present\":true,\"bat_pct\":%d,\"bat_mv\":%d,\"bat_chg\":%s,\"bat_ma\":%d,"
                 "\"sleep_duration_sec\":%d,\"sleep_avg_ma\":%d}",
                 event, power_mode ? power_mode : "awake", reason ? reason : "",
                 STORY_PAL_APP_VERSION, bat.percent, bat.voltage_mv,
                 bat.charging ? "true" : "false", bat.average_current_ma,
                 sleep_duration_sec, sleep_avg_ma);
    } else {
        snprintf(body, sizeof(body),
                 "{\"event\":\"%s\",\"power_mode\":\"%s\",\"reason\":\"%s\",\"fw\":\"%s\","
                 "\"bat_present\":false,\"sleep_duration_sec\":%d,\"sleep_avg_ma\":%d}",
                 event, power_mode ? power_mode : "awake", reason ? reason : "",
                 STORY_PAL_APP_VERSION, sleep_duration_sec, sleep_avg_ma);
    }
    char resp[96];
    int status = 0;
    return net_client_post_json("/api/device/power_event", body, 1800, resp, sizeof(resp), &status);
}

void net_client_build_url(const char *path, char *out_buf, size_t cap)
{
    if (!out_buf || cap == 0) return;
    if (path && (strncmp(path, "http://", 7) == 0 || strncmp(path, "https://", 8) == 0)) {
        utf8_copy(out_buf, cap, path);
        return;
    }
    char host[64];
    if (s_host_lock) {
        xSemaphoreTake(s_host_lock, portMAX_DELAY);
        utf8_copy(host, sizeof(host), s_resolved_host);
        xSemaphoreGive(s_host_lock);
    } else {
        utf8_copy(host, sizeof(host), CONFIG_STORY_PAL_SERVER_FALLBACK_IP);
    }
    const char *slash = (path && path[0] == '/') ? "" : "/";
    snprintf(out_buf, cap, "http://%s:%d%s%s",
             host, CONFIG_STORY_PAL_SERVER_PORT, slash, path ? path : "");
}

void net_client_append_battery_query(char *path_buf, size_t cap)
{
    if (!path_buf || cap == 0) return;
    battery_state_t bat;
    app_state_get_battery(&bat);
    if (!bat.valid) return;

    size_t len = strlen(path_buf);
    if (len + 4 >= cap) return;
    const char *sep = strchr(path_buf, '?') ? "&" : "?";
    if (bat.present) {
        power_state_t pwr;
        app_state_get_power(&pwr);
        const char *pm = (bat.charging || bat.charge_done) ? "charging" : power_mode_name(pwr.mode);
        int n = snprintf(path_buf + len, cap - len,
                         "%sbat_present=1&bat_pct=%d&bat_mv=%d&bat_chg=%d&bat_full=%d&bat_usb=%d&bat_ma=%d&pm=%s",
                         sep, bat.percent, bat.voltage_mv, bat.charging ? 1 : 0,
                         bat.charge_done ? 1 : 0, bat.usb_present ? 1 : 0, bat.average_current_ma, pm);
        if (n > 0 && len + (size_t)n < cap) {
            len += (size_t)n;
            if (bat.time_to_empty_min >= 0) {
                snprintf(path_buf + len, cap - len, "&bat_tte=%d", bat.time_to_empty_min);
                len = strlen(path_buf);
            }
            if (bat.time_to_full_min >= 0) {
                snprintf(path_buf + len, cap - len, "&bat_ttf=%d", bat.time_to_full_min);
                len = strlen(path_buf);
            }
            if (bat.design_mah > 0) {
                snprintf(path_buf + len, cap - len, "&bat_rem=%d&bat_fcc=%d&bat_dc=%d",
                         bat.remaining_mah, bat.full_mah, bat.design_mah);
            }
        }
    } else {
        snprintf(path_buf + len, cap - len,
                 "%sbat_present=0&bat_chg=0&bat_full=0&bat_usb=%d&pm=awake",
                 sep, bat.usb_present ? 1 : 0);
    }
}

static const char *mode_short_name(app_mode_t m)
{
    switch (m) {
    case APP_MODE_IDLE:         return "idle";
    case APP_MODE_LISTENING:    return "listen";
    case APP_MODE_THINKING:     return "think";
    case APP_MODE_PLAYING:      return "play";
    case APP_MODE_REJECT:       return "reject";
    case APP_MODE_SLEEP:        return "sleep";
    case APP_MODE_OTA:          return "ota";
    case APP_MODE_TASK_ACTIVE:  return "task";
    case APP_MODE_TASK_PENDING: return "pending";
    case APP_MODE_TASK_RESULT:  return "result";
    case APP_MODE_NO_CARROTS:   return "nocarrot";
    case APP_MODE_PARENT_HOME:  return "parent";
    default:                    return "other";
    }
}

bool net_client_get_json(const char *path, int timeout_ms, char *out_buf, size_t out_cap, int *status_out)
{
    if (!s_wifi_up || !path || !out_buf || out_cap < 2) return false;
    return http_get_json(path, true, timeout_ms, out_buf, out_cap, status_out);
}

bool net_client_post_json(const char *path, const char *json_body, int timeout_ms,
                          char *out_buf, size_t out_cap, int *status_out)
{
    if (!s_wifi_up || !path || !out_buf || out_cap < 2) return false;
    char url[256];
    net_client_build_url(path, url, sizeof(url));

    HttpBuf hb = {out_buf, 0, out_cap};
    out_buf[0] = '\0';

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = timeout_ms;
    cfg.event_handler = http_buf_event_handler;
    cfg.user_data = &hb;
    cfg.buffer_size = 2048;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return false;

    esp_http_client_set_header(client, "Content-Type", "application/json");
    if (CONFIG_STORY_PAL_DEVICE_TOKEN[0]) {
        esp_http_client_set_header(client, "X-Device-Token", CONFIG_STORY_PAL_DEVICE_TOKEN);
    }
    const char *body_str = (json_body && json_body[0]) ? json_body : "{}";
    esp_http_client_set_post_field(client, body_str, (int)strlen(body_str));

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if (status_out) *status_out = status;
    return err == ESP_OK && status >= 200 && status < 300;
}

bool net_client_fetch_config(void)
{
    if (!s_wifi_up) return false;
    constexpr size_t kBodyCap = 1536;
    auto *body = (char *)heap_caps_malloc(kBodyCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body) return false;
    int status = 0;

    device_config_t cfg;
    app_state_get_config(&cfg);
    app_mode_t cur_mode = app_state_get_mode();
    int loc_h = -1, loc_m = -1;
    day_slot_t slot = time_of_day_current_slot(&cfg.day_slots, &loc_h, &loc_m);
    const day_slot_info_t *sinfo = time_of_day_slot_info(slot);
    char time_buf[24];
    if (loc_h >= 0 && loc_h <= 23 && loc_m >= 0 && loc_m <= 59) {
        snprintf(time_buf, sizeof(time_buf), "%02d:%02d", loc_h, loc_m);
    } else {
        snprintf(time_buf, sizeof(time_buf), "unsynced");
    }
    char path[320];
    snprintf(path, sizeof(path), "/api/device/config?fw=%s&mode=%s&slot=%s&time=%s",
             STORY_PAL_APP_VERSION, mode_short_name(cur_mode), sinfo->key, time_buf);
    net_client_append_battery_query(path, sizeof(path));

    if (!http_get_json(path, true, 5000, body, kBodyCap, &status)) {
        ESP_LOGW(TAG, "GET /api/device/config failed (HTTP %d)", status);
        heap_caps_free(body);
        app_state_set_backend(s_resolved_label, false);
        return false;
    }

    cJSON *root = cJSON_Parse(body);
    heap_caps_free(body);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    app_state_get_config(&cfg);
    const cJSON *j_vol = cJSON_GetObjectItemCaseSensitive(root, "max_volume");
    const cJSON *j_sleep = cJSON_GetObjectItemCaseSensitive(root, "sleep_timer_minutes");
    const cJSON *j_sil = cJSON_GetObjectItemCaseSensitive(root, "vad_silence_ms");
    const cJSON *j_thr = cJSON_GetObjectItemCaseSensitive(root, "vad_threshold");
    const cJSON *j_skill = cJSON_GetObjectItemCaseSensitive(root, "active_skill");
    const cJSON *j_ota = cJSON_GetObjectItemCaseSensitive(root, "ota_version");
    const cJSON *j_prev = cJSON_GetObjectItemCaseSensitive(root, "preview_free_sec");
    const cJSON *j_maxp = cJSON_GetObjectItemCaseSensitive(root, "max_previews_per_turn");
    const cJSON *j_stars = cJSON_GetObjectItemCaseSensitive(root, "stars_per_carrot");
    const cJSON *j_cap = cJSON_GetObjectItemCaseSensitive(root, "daily_listening_cap");
    const cJSON *j_hold = cJSON_GetObjectItemCaseSensitive(root, "parent_confirm_hold_ms");
    const cJSON *j_rot = cJSON_GetObjectItemCaseSensitive(root, "screen_rotation");
    const cJSON *j_bdim = cJSON_GetObjectItemCaseSensitive(root, "battery_dim_minutes");
    const cJSON *j_bslp = cJSON_GetObjectItemCaseSensitive(root, "battery_sleep_minutes");
    const cJSON *j_bcap = cJSON_GetObjectItemCaseSensitive(root, "battery_capacity_mah");
    const cJSON *j_low_bat_tts = cJSON_GetObjectItemCaseSensitive(root, "low_battery_tts_url");

    if (cJSON_IsNumber(j_vol)) cfg.max_volume = j_vol->valueint;
    if (cJSON_IsNumber(j_sleep)) cfg.sleep_timer_minutes = j_sleep->valueint;
    if (cJSON_IsNumber(j_sil)) cfg.vad_silence_ms = j_sil->valueint;
    if (cJSON_IsNumber(j_thr)) cfg.vad_threshold = (float)j_thr->valuedouble;
    if (cJSON_IsString(j_skill)) utf8_copy(cfg.active_skill, sizeof(cfg.active_skill), j_skill->valuestring);
    if (cJSON_IsString(j_ota)) utf8_copy(cfg.ota_version, sizeof(cfg.ota_version), j_ota->valuestring);
    if (cJSON_IsNumber(j_prev)) cfg.preview_free_sec = j_prev->valueint;
    if (cJSON_IsNumber(j_maxp)) cfg.max_previews_per_turn = j_maxp->valueint;
    if (cJSON_IsNumber(j_stars)) cfg.stars_per_carrot = j_stars->valueint;
    if (cJSON_IsNumber(j_cap)) cfg.daily_listening_cap = j_cap->valueint;
    if (cJSON_IsNumber(j_hold)) cfg.parent_confirm_hold_ms = j_hold->valueint;
    if (cJSON_IsNumber(j_rot)) {
        int r = j_rot->valueint;
        if (r == 0 || r == 90 || r == 180 || r == 270) cfg.screen_rotation = r;
    }
    if (cJSON_IsNumber(j_bdim)) cfg.battery_dim_minutes = j_bdim->valueint;
    if (cJSON_IsNumber(j_bslp)) cfg.battery_sleep_minutes = j_bslp->valueint;
    if (cJSON_IsNumber(j_bcap) && j_bcap->valueint >= 200 && j_bcap->valueint <= 10000) {
        cfg.battery_capacity_mah = j_bcap->valueint;
    }
    if (cJSON_IsString(j_low_bat_tts) && j_low_bat_tts->valuestring[0]) {
        utf8_copy(cfg.low_battery_tts_url, sizeof(cfg.low_battery_tts_url), j_low_bat_tts->valuestring);
    }

    /* Optional configurable day-slot boundaries from backend (falls back to Kconfig defaults) */
    const cJSON *j_sm = cJSON_GetObjectItemCaseSensitive(root, "slot_morning_start");
    const cJSON *j_sn = cJSON_GetObjectItemCaseSensitive(root, "slot_noon_start");
    const cJSON *j_sa = cJSON_GetObjectItemCaseSensitive(root, "slot_afternoon_start");
    const cJSON *j_se = cJSON_GetObjectItemCaseSensitive(root, "slot_evening_start");
    const cJSON *j_sni = cJSON_GetObjectItemCaseSensitive(root, "slot_night_start");
    day_slot_config_t cand_slots = cfg.day_slots;
    bool got_any_slot = false;
    auto apply_slot = [&](const cJSON *item, uint16_t *dst) {
        if (cJSON_IsString(item) && item->valuestring) {
            int parsed = day_slot_parse_hhmm(item->valuestring);
            if (parsed >= 0) {
                *dst = (uint16_t)parsed;
                got_any_slot = true;
            }
        }
    };
    apply_slot(j_sm, &cand_slots.morning_min);
    apply_slot(j_sn, &cand_slots.noon_min);
    apply_slot(j_sa, &cand_slots.afternoon_min);
    apply_slot(j_se, &cand_slots.evening_min);
    apply_slot(j_sni, &cand_slots.night_min);
    if (got_any_slot && day_slot_config_is_valid(&cand_slots)) {
        cfg.day_slots = cand_slots;
    }

    cJSON_Delete(root);

    app_state_set_config(&cfg);
    app_state_set_backend(s_resolved_label, true);
    ESP_LOGI(TAG, "GET /api/device/config OK (200): host=%s max_vol=%d vad_sil=%dms skill=%s",
             s_resolved_label, cfg.max_volume, cfg.vad_silence_ms, cfg.active_skill);

    maybe_mark_ota_valid();
    return true;
}

bool net_client_wait_wifi_ready(int timeout_ms)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000LL;
    while (!net_client_is_wifi_ready()) {
        if (s_suspended_for_sleep || esp_timer_get_time() >= deadline) return false;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return true;
}

namespace {

HttpBuf s_voice_hb = {nullptr, 0, 0};
constexpr int64_t kVoiceClientMaxAgeUs = 20000000LL; /* backend keep-alive is 30 s */

void voice_prepare_task(void *)
{
    int64_t t0 = esp_timer_get_time();
    if (!s_suspended_for_sleep) esp_wifi_set_ps(WIFI_PS_NONE);
    bool up = net_client_wait_wifi_ready(10000);
    int wifi_wait_ms = (int)((esp_timer_get_time() - t0) / 1000LL);
    if (up && s_voice_lock && xSemaphoreTake(s_voice_lock, pdMS_TO_TICKS(1000)) == pdTRUE) {
        drop_voice_client_locked();
        char url[256];
        net_client_build_url("/api/health", url, sizeof(url));
        static char scratch[256];
        s_voice_hb = {scratch, 0, sizeof(scratch)};
        esp_http_client_config_t cfg = {};
        cfg.url = url;
        cfg.method = HTTP_METHOD_GET;
        cfg.timeout_ms = 4000;
        cfg.event_handler = http_buf_event_handler;
        cfg.user_data = &s_voice_hb;
        cfg.buffer_size = 2048;
        cfg.buffer_size_tx = 4096;
        cfg.keep_alive_enable = true;
        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (client) {
            int64_t h0 = esp_timer_get_time();
            esp_err_t err = esp_http_client_perform(client);
            int status = esp_http_client_get_status_code(client);
            int health_ms = (int)((esp_timer_get_time() - h0) / 1000LL);
            s_voice_prep_ms = health_ms;
            if (err == ESP_OK && status == 200) {
                s_voice_client = client;
                s_voice_client_ready_us = esp_timer_get_time();
                ESP_LOGI(TAG, "voice link warm: wifi_wait=%dms health=%dms (keep-alive)", wifi_wait_ms, health_ms);
            } else {
                ESP_LOGW(TAG, "voice link warm-up failed: err=%s status=%d after %dms",
                         esp_err_to_name(err), status, health_ms);
                esp_http_client_cleanup(client);
            }
        }
        xSemaphoreGive(s_voice_lock);
    } else if (!up) {
        ESP_LOGW(TAG, "voice link warm-up: Wi-Fi not ready after %dms", wifi_wait_ms);
    }
    s_voice_prep_running.store(false);
    vTaskDeleteWithCaps(nullptr);
}

} // namespace

void net_client_voice_prepare(void)
{
    if (s_voice_prep_running.exchange(true)) return;
    if (xTaskCreatePinnedToCoreWithCaps(voice_prepare_task, "voice_prep", 6144, nullptr, 5, nullptr, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_voice_prep_running.store(false);
    }
}

int net_client_last_voice_prep_ms(void)
{
    return s_voice_prep_ms;
}

bool net_client_post_voice_turn(const uint8_t *wav_buf, size_t wav_len, bool free_preview,
                                voice_turn_result_t *out)
{
    return net_client_post_voice_turn_ex(wav_buf, wav_len, free_preview, nullptr, out);
}

bool net_client_post_voice_turn_ex(const uint8_t *wav_buf, size_t wav_len, bool free_preview,
                                   const voice_capture_meta_t *meta, voice_turn_result_t *out)
{
    if (!wav_buf || wav_len < 44 || !out) return false;
    memset(out, 0, sizeof(*out));
    /* Right after a wake the station may still be (re)associating: wait instead of failing. */
    if (!net_client_wait_wifi_ready(8000)) return false;

    /* Hold HIGH_PERF (240 MHz + no auto light sleep) + WIFI_PS_NONE for the whole upload + response. */
    power_mgr_acquire_active();
    esp_wifi_set_ps(WIFI_PS_NONE);
    vTaskDelay(pdMS_TO_TICKS(30)); /* Let AP register PS-OFF cleanly before bulk TCP TX */

    char url[256];
    net_client_build_url(free_preview ? "/api/voice/turn?free_preview=true" : "/api/voice/turn",
                         url, sizeof(url));

    constexpr size_t kRespCap = 4096;
    auto *resp_buf = (char *)heap_caps_malloc(kRespCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp_buf) {
        power_mgr_release_active();
        return false;
    }
    resp_buf[0] = '\0';

    char hv_cap[16] = "", hv_speech[16] = "", hv_vad[48] = "", hv_raw[16] = "";
    if (meta) {
        snprintf(hv_cap, sizeof(hv_cap), "%lu", (unsigned long)meta->capture_ms);
        snprintf(hv_speech, sizeof(hv_speech), "%lu", (unsigned long)meta->speech_ms);
        snprintf(hv_vad, sizeof(hv_vad), "%.0f/%.0f/%.0f", meta->floor_rms, meta->thr, meta->max_rms);
        snprintf(hv_raw, sizeof(hv_raw), "%lu", (unsigned long)meta->raw_bytes);
    }
    auto set_turn_headers = [&](esp_http_client_handle_t c) {
        esp_http_client_set_header(c, "Content-Type", "audio/wav");
        if (CONFIG_STORY_PAL_DEVICE_TOKEN[0]) {
            esp_http_client_set_header(c, "X-Device-Token", CONFIG_STORY_PAL_DEVICE_TOKEN);
        }
        esp_http_client_set_header(c, "X-SP-Fw", STORY_PAL_APP_VERSION);
        if (meta) {
            esp_http_client_set_header(c, "X-SP-Cap-Ms", hv_cap);
            esp_http_client_set_header(c, "X-SP-Speech-Ms", hv_speech);
            esp_http_client_set_header(c, "X-SP-Stop", meta->stop_reason ? meta->stop_reason : "-");
            esp_http_client_set_header(c, "X-SP-Vad", hv_vad);
            esp_http_client_set_header(c, "X-SP-Raw-Bytes", hv_raw);
        }
        esp_http_client_set_post_field(c, (const char *)wav_buf, (int)wav_len);
    };

    esp_err_t err = ESP_FAIL;
    int status = 0;
    int64_t t_start_us = esp_timer_get_time();
    bool used_warm = false;

    /* 1) Reuse the keep-alive connection warmed while the child was speaking. Waits for an
     *    in-flight warm-up (it is the same link the upload needs anyway). */
    if (s_voice_lock && xSemaphoreTake(s_voice_lock, pdMS_TO_TICKS(6000)) == pdTRUE) {
        if (s_voice_client && esp_timer_get_time() - s_voice_client_ready_us < kVoiceClientMaxAgeUs) {
            esp_http_client_handle_t c = s_voice_client;
            s_voice_hb = {resp_buf, 0, kRespCap};
            esp_http_client_set_url(c, url);
            esp_http_client_set_method(c, HTTP_METHOD_POST);
            esp_http_client_set_timeout_ms(c, 20000);
            set_turn_headers(c);
            ESP_LOGI(TAG, "POST %s (%u bytes WAV, warm keep-alive)", url, (unsigned)wav_len);
            err = esp_http_client_perform(c);
            status = esp_http_client_get_status_code(c);
            used_warm = (err == ESP_OK && status == 200);
            if (!used_warm) {
                ESP_LOGW(TAG, "warm POST failed (err=%s status=%d after %ldms) -> fresh connection",
                         esp_err_to_name(err), status, (long)((esp_timer_get_time() - t_start_us) / 1000));
                resp_buf[0] = '\0';
            }
        }
        drop_voice_client_locked(); /* one turn per warm connection */
        xSemaphoreGive(s_voice_lock);
    }

    /* 2) Fresh connection fallback (no warm link, stale, or the server closed it). */
    if (!used_warm) {
        HttpBuf hb = {resp_buf, 0, kRespCap};
        esp_http_client_config_t cfg = {};
        cfg.url = url;
        cfg.method = HTTP_METHOD_POST;
        cfg.timeout_ms = 20000; /* Bounded 20 s timeout; single buffered Content-Length POST */
        cfg.event_handler = http_buf_event_handler;
        cfg.user_data = &hb;
        cfg.buffer_size = 2048;
        cfg.buffer_size_tx = 4096;
        cfg.keep_alive_enable = false;

        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (!client) {
            heap_caps_free(resp_buf);
            power_mgr_release_active();
            return false;
        }
        set_turn_headers(client);
        esp_http_client_set_header(client, "Connection", "close");
        ESP_LOGI(TAG, "POST %s (%u bytes WAV)", url, (unsigned)wav_len);
        err = esp_http_client_perform(client);
        status = esp_http_client_get_status_code(client);
        esp_http_client_cleanup(client);
    }
    ESP_LOGI(TAG, "voice POST done: %ldms warm=%d status=%d",
             (long)((esp_timer_get_time() - t_start_us) / 1000), used_warm ? 1 : 0, status);
    power_mgr_release_active();

    if (err != ESP_OK || status != 200) {
        ESP_LOGW(TAG, "POST /api/voice/turn failed: err=%s status=%d elapsed=%ldms",
                 esp_err_to_name(err), status, (long)((esp_timer_get_time() - t_start_us) / 1000));
        heap_caps_free(resp_buf);
        return false;
    }

    cJSON *root = cJSON_Parse(resp_buf);
    heap_caps_free(resp_buf);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    out->ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "ok"));
    out->safe = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "safe"));
    const cJSON *jmood = cJSON_GetObjectItemCaseSensitive(root, "mood");
    const cJSON *jtr = cJSON_GetObjectItemCaseSensitive(root, "transcript");
    const cJSON *jact = cJSON_GetObjectItemCaseSensitive(root, "action");
    const cJSON *jrep = cJSON_GetObjectItemCaseSensitive(root, "reply_text");
    const cJSON *jtts = cJSON_GetObjectItemCaseSensitive(root, "tts_url");
    const cJSON *jsleep = cJSON_GetObjectItemCaseSensitive(root, "sleep_minutes");
    const cJSON *jvol = cJSON_GetObjectItemCaseSensitive(root, "volume_delta");
    const cJSON *jstory = cJSON_GetObjectItemCaseSensitive(root, "story");
    const cJSON *jblk = cJSON_GetObjectItemCaseSensitive(root, "blocked_reason");
    const cJSON *jtid = cJSON_GetObjectItemCaseSensitive(root, "turn_id");
    if (cJSON_IsString(jtid)) utf8_copy(out->turn_id, sizeof(out->turn_id), jtid->valuestring);

    if (cJSON_IsString(jmood)) utf8_copy(out->mood, sizeof(out->mood), jmood->valuestring);
    if (cJSON_IsString(jtr)) utf8_copy(out->transcript, sizeof(out->transcript), jtr->valuestring);
    if (cJSON_IsString(jact)) utf8_copy(out->action, sizeof(out->action), jact->valuestring);
    if (cJSON_IsString(jrep)) utf8_copy(out->reply_text, sizeof(out->reply_text), jrep->valuestring);
    if (cJSON_IsString(jtts)) utf8_copy(out->tts_url, sizeof(out->tts_url), jtts->valuestring);
    if (cJSON_IsString(jblk)) utf8_copy(out->blocked_reason, sizeof(out->blocked_reason), jblk->valuestring);
    if (cJSON_IsNumber(jsleep)) out->sleep_minutes = jsleep->valueint;
    if (cJSON_IsNumber(jvol)) out->volume_delta = jvol->valueint;

    if (cJSON_IsObject(jstory)) {
        const cJSON *sid = cJSON_GetObjectItemCaseSensitive(jstory, "id");
        const cJSON *stitle = cJSON_GetObjectItemCaseSensitive(jstory, "title");
        const cJSON *surl = cJSON_GetObjectItemCaseSensitive(jstory, "audio_url");
        const cJSON *sdur = cJSON_GetObjectItemCaseSensitive(jstory, "duration_sec");
        if (cJSON_IsString(surl) && surl->valuestring[0]) {
            out->has_story = true;
            if (cJSON_IsString(sid)) utf8_copy(out->story_id, sizeof(out->story_id), sid->valuestring);
            if (cJSON_IsString(stitle)) utf8_copy(out->story_title, sizeof(out->story_title), stitle->valuestring);
            utf8_copy(out->story_audio_url, sizeof(out->story_audio_url), surl->valuestring);
            if (cJSON_IsNumber(sdur)) out->story_duration_sec = sdur->valueint;
        }
    }

    cJSON_Delete(root);
    return out->ok;
}

bool net_client_post_next_story(const char *exclude_id, bool free_preview, voice_turn_result_t *out)
{
    if (!out || !s_wifi_up) return false;
    memset(out, 0, sizeof(*out));
    power_mgr_acquire_active();
    esp_wifi_set_ps(WIFI_PS_NONE);

    char url[256];
    net_client_build_url("/api/story/next", url, sizeof(url));

    char req_body[160];
    if (exclude_id && exclude_id[0]) {
        snprintf(req_body, sizeof(req_body), "{\"exclude_id\":\"%s\",\"free_preview\":%s}",
                 exclude_id, free_preview ? "true" : "false");
    } else {
        snprintf(req_body, sizeof(req_body), "{\"free_preview\":%s}", free_preview ? "true" : "false");
    }

    constexpr size_t kRespCap = 4096;
    auto *resp_buf = (char *)heap_caps_malloc(kRespCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!resp_buf) {
        power_mgr_release_active();
        return false;
    }
    resp_buf[0] = '\0';

    HttpBuf hb = {resp_buf, 0, kRespCap};
    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = HTTP_METHOD_POST;
    cfg.timeout_ms = 18000; /* Instant on cached stories; bounded wait on cold fetch */
    cfg.event_handler = http_buf_event_handler;
    cfg.user_data = &hb;
    cfg.buffer_size = 2048;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        heap_caps_free(resp_buf);
        power_mgr_release_active();
        return false;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    if (CONFIG_STORY_PAL_DEVICE_TOKEN[0]) {
        esp_http_client_set_header(client, "X-Device-Token", CONFIG_STORY_PAL_DEVICE_TOKEN);
    }
    esp_http_client_set_post_field(client, req_body, (int)strlen(req_body));

    ESP_LOGI(TAG, "POST %s exclude=%s", url, (exclude_id && exclude_id[0]) ? exclude_id : "(none)");
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    power_mgr_release_active();

    if (err != ESP_OK || status != 200) {
        ESP_LOGW(TAG, "POST /api/story/next failed: err=%s status=%d", esp_err_to_name(err), status);
        heap_caps_free(resp_buf);
        return false;
    }

    cJSON *root = cJSON_Parse(resp_buf);
    heap_caps_free(resp_buf);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    out->ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "ok"));
    out->safe = true;
    utf8_copy(out->action, sizeof(out->action), "next");
    const cJSON *jrep = cJSON_GetObjectItemCaseSensitive(root, "reply_text");
    const cJSON *jtts = cJSON_GetObjectItemCaseSensitive(root, "tts_url");
    const cJSON *jstory = cJSON_GetObjectItemCaseSensitive(root, "story");
    const cJSON *jblk = cJSON_GetObjectItemCaseSensitive(root, "blocked_reason");
    if (cJSON_IsString(jrep)) utf8_copy(out->reply_text, sizeof(out->reply_text), jrep->valuestring);
    if (cJSON_IsString(jtts)) utf8_copy(out->tts_url, sizeof(out->tts_url), jtts->valuestring);
    if (cJSON_IsString(jblk)) utf8_copy(out->blocked_reason, sizeof(out->blocked_reason), jblk->valuestring);

    if (cJSON_IsObject(jstory)) {
        const cJSON *sid = cJSON_GetObjectItemCaseSensitive(jstory, "id");
        const cJSON *stitle = cJSON_GetObjectItemCaseSensitive(jstory, "title");
        const cJSON *surl = cJSON_GetObjectItemCaseSensitive(jstory, "audio_url");
        const cJSON *sdur = cJSON_GetObjectItemCaseSensitive(jstory, "duration_sec");
        if (cJSON_IsString(surl) && surl->valuestring[0]) {
            out->has_story = true;
            if (cJSON_IsString(sid)) utf8_copy(out->story_id, sizeof(out->story_id), sid->valuestring);
            if (cJSON_IsString(stitle)) utf8_copy(out->story_title, sizeof(out->story_title), stitle->valuestring);
            utf8_copy(out->story_audio_url, sizeof(out->story_audio_url), surl->valuestring);
            if (cJSON_IsNumber(sdur)) out->story_duration_sec = sdur->valueint;
        }
    }

    cJSON_Delete(root);
    return (out->ok && out->has_story) || out->blocked_reason[0] != '\0';
}

bool net_client_fetch_ota_latest(ota_latest_info_t *out)
{
    if (!out || !s_wifi_up) return false;
    memset(out, 0, sizeof(*out));
    char body[1024];
    int status = 0;
    if (!http_get_json("/api/ota/latest", false, 5000, body, sizeof(body), &status)) {
        return false;
    }
    cJSON *root = cJSON_Parse(body);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    out->available = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "available"));
    const cJSON *jver = cJSON_GetObjectItemCaseSensitive(root, "version");
    const cJSON *jnotes = cJSON_GetObjectItemCaseSensitive(root, "notes");
    const cJSON *jsha = cJSON_GetObjectItemCaseSensitive(root, "sha256");
    const cJSON *jsize = cJSON_GetObjectItemCaseSensitive(root, "size");
    const cJSON *jurl = cJSON_GetObjectItemCaseSensitive(root, "download_url");
    if (cJSON_IsString(jver)) utf8_copy(out->version, sizeof(out->version), jver->valuestring);
    if (cJSON_IsString(jnotes)) utf8_copy(out->notes, sizeof(out->notes), jnotes->valuestring);
    if (cJSON_IsString(jsha)) utf8_copy(out->sha256, sizeof(out->sha256), jsha->valuestring);
    if (cJSON_IsNumber(jsize)) out->size = jsize->valueint;
    if (cJSON_IsString(jurl)) utf8_copy(out->download_url, sizeof(out->download_url), jurl->valuestring);
    cJSON_Delete(root);
    return true;
}
