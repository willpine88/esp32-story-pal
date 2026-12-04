/* SPDX-License-Identifier: Apache-2.0
 * Wi-Fi OTA updater: checks GET /api/ota/latest, verifies SHA-256 while writing inactive OTA slot. */
#include "ota_updater.h"

#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_state.h"
#include "audio_player.h"
#include "battery_mgr.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "net_client.h"
#include "power_mgr.h"

static const char *TAG = "ota_updater";

namespace {

TaskHandle_t s_ota_task = nullptr;
std::atomic<bool> s_manual_trigger{false};
std::atomic<bool> s_silent_trigger{false};

/* Compare semver strings like "0.2.0" vs "0.1.0". Returns >0 if a > b. */
int compare_versions(const char *a, const char *b)
{
    int amaj = 0, amin = 0, apat = 0;
    int bmaj = 0, bmin = 0, bpat = 0;
    int an = sscanf(a ? a : "", "%d.%d.%d", &amaj, &amin, &apat);
    int bn = sscanf(b ? b : "", "%d.%d.%d", &bmaj, &bmin, &bpat);
    if (an >= 2 && bn >= 2) {
        if (amaj != bmaj) return amaj - bmaj;
        if (amin != bmin) return amin - bmin;
        return apat - bpat;
    }
    return strcmp(a ? a : "", b ? b : "");
}

bool perform_ota_update(const ota_latest_info_t &info)
{
    const esp_partition_t *update_part = esp_ota_get_next_update_partition(nullptr);
    if (!update_part) {
        ESP_LOGE(TAG, "no inactive OTA partition available");
        return false;
    }
    if (info.size <= 0 || (uint32_t)info.size > update_part->size) {
        ESP_LOGE(TAG, "OTA image size %d invalid for partition %s (%lu B)",
                 info.size, update_part->label, (unsigned long)update_part->size);
        return false;
    }

    audio_player_stop_sync();
    power_mgr_boost_now();
    app_state_set_ota_progress(info.version, 0);
    app_state_set_mode(APP_MODE_OTA);

    char url[256];
    net_client_build_url(info.download_url[0] ? info.download_url : "/api/ota/firmware.bin",
                         url, sizeof(url));
    ESP_LOGI(TAG, "Starting OTA v%s (%d B) -> %s from %s",
             info.version, info.size, update_part->label, url);

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = 20000;
    cfg.buffer_size = 4096;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) {
        app_state_set_mode(APP_MODE_IDLE);
        return false;
    }

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA HTTP open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        app_state_set_notice("Lỗi tải bản cập nhật OTA", 3000);
        app_state_set_mode(APP_MODE_IDLE);
        return false;
    }

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        ESP_LOGE(TAG, "OTA HTTP status %d", status);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        app_state_set_notice("Không tải được firmware OTA", 3000);
        app_state_set_mode(APP_MODE_IDLE);
        return false;
    }

    esp_ota_handle_t ota_handle = 0;
    err = esp_ota_begin(update_part, (size_t)info.size, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        app_state_set_notice("Lỗi chuẩn bị phân vùng OTA", 3000);
        app_state_set_mode(APP_MODE_IDLE);
        return false;
    }

    auto *buf = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    mbedtls_sha256_context sha_ctx;
    mbedtls_sha256_init(&sha_ctx);
    mbedtls_sha256_starts(&sha_ctx, 0);

    size_t received = 0;
    uint8_t last_pct = 0;
    bool ok = (buf != nullptr);

    while (ok) {
        int r = esp_http_client_read(client, (char *)buf, 4096);
        if (r < 0) {
            ESP_LOGE(TAG, "OTA read failed at %u/%d", (unsigned)received, info.size);
            ok = false;
            break;
        }
        if (r == 0) break;

        mbedtls_sha256_update(&sha_ctx, buf, (size_t)r);
        err = esp_ota_write(ota_handle, buf, (size_t)r);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            ok = false;
            break;
        }
        received += (size_t)r;
        uint8_t pct = (uint8_t)((received * 100ULL) / (size_t)info.size);
        if (pct > 100) pct = 100;
        if (pct != last_pct) {
            app_state_set_ota_progress(info.version, pct);
            last_pct = pct;
        }
    }

    uint8_t digest[32] = {};
    mbedtls_sha256_finish(&sha_ctx, digest);
    mbedtls_sha256_free(&sha_ctx);
    if (buf) heap_caps_free(buf);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    char hex_sha[65];
    for (int i = 0; i < 32; i++) {
        snprintf(hex_sha + i * 2, 3, "%02x", digest[i]);
    }
    hex_sha[64] = '\0';

    if (!ok || (int)received != info.size) {
        ESP_LOGE(TAG, "OTA incomplete: got %u expected %d", (unsigned)received, info.size);
        esp_ota_abort(ota_handle);
        app_state_set_notice("Tải OTA bị gián đoạn", 3000);
        app_state_set_mode(APP_MODE_IDLE);
        return false;
    }

    if (info.sha256[0] && strcasecmp(hex_sha, info.sha256) != 0) {
        ESP_LOGE(TAG, "OTA SHA-256 mismatch! got=%s want=%s", hex_sha, info.sha256);
        esp_ota_abort(ota_handle);
        app_state_set_notice("Lỗi kiểm tra SHA-256 OTA", 3500);
        app_state_set_mode(APP_MODE_IDLE);
        return false;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        app_state_set_notice("Firmware OTA không hợp lệ", 3500);
        app_state_set_mode(APP_MODE_IDLE);
        return false;
    }

    err = esp_ota_set_boot_partition(update_part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        app_state_set_notice("Không thể chuyển phân vùng OTA", 3500);
        app_state_set_mode(APP_MODE_IDLE);
        return false;
    }

    app_state_set_ota_progress(info.version, 100);
    ESP_LOGI(TAG, "OTA v%s verified (SHA-256 OK) and staged on %s! Rebooting...",
             info.version, update_part->label);
    power_mgr_mark_ota_reboot();
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return true;
}

void ota_task(void *)
{
    /* Wait 30s after boot before first automatic idle check */
    uint32_t idle_ticks_sec = 0;
    bool first_auto_done = false;

    while (true) {
        bool manual = s_manual_trigger.exchange(false);
        bool silent = s_silent_trigger.exchange(false);
        uint32_t wait_sec = first_auto_done ? 60 : 5;
        if (!manual && !silent) {
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_sec * 1000U));
            manual = s_manual_trigger.exchange(false);
            silent = s_silent_trigger.exchange(false);
        }

        if (!net_client_is_wifi_ready()) {
            if (silent) s_silent_trigger.store(true); /* retry once Wi-Fi connects */
            continue;
        }

        bool should_check = manual || silent;
        app_mode_t cur_mode = app_state_get_mode();
        bool is_resting = (cur_mode == APP_MODE_IDLE || cur_mode == APP_MODE_SLEEP) &&
                          !audio_player_is_active();
        if (!should_check && is_resting) {
            idle_ticks_sec += wait_sec;
            power_state_t pwr = {};
            app_state_get_power(&pwr);
            uint32_t period_sec = pwr.on_battery ? 300 : 120;
            if ((!first_auto_done && idle_ticks_sec >= 25) || idle_ticks_sec >= period_sec) {
                should_check = true;
                first_auto_done = true;
                idle_ticks_sec = 0;
            }
        }

        if (!should_check) continue;
        cur_mode = app_state_get_mode();
        if (!manual && ((cur_mode != APP_MODE_IDLE && cur_mode != APP_MODE_SLEEP) ||
                        audio_player_is_active())) continue;

        ota_latest_info_t info = {};
        if (!net_client_fetch_ota_latest(&info)) {
            if (manual) app_state_set_notice("Không kiểm tra được OTA", 2500);
            continue;
        }

        if (info.available && info.version[0] && compare_versions(info.version, STORY_PAL_APP_VERSION) > 0) {
            if (!battery_mgr_is_safe_for_ota()) {
                ESP_LOGW(TAG, "Deferring OTA v%s: battery too low (<25%%) and not charging", info.version);
                if (manual) app_state_set_notice("Pin yếu (<25%), hãy cắm sạc trước khi OTA!", 3500);
                continue;
            }
            ESP_LOGI(TAG, "New firmware available: v%s (current v%s)", info.version, STORY_PAL_APP_VERSION);
            perform_ota_update(info);
        } else if (manual) {
            char msg[64];
            snprintf(msg, sizeof(msg), "Đã là bản mới nhất v%s", STORY_PAL_APP_VERSION);
            app_state_set_notice(msg, 2800);
        }
    }
}

} // namespace

void ota_updater_init(void)
{
    xTaskCreatePinnedToCore(ota_task, "ota_updater", 6144, nullptr, 3, &s_ota_task, 1);
}

void ota_updater_check_now(void)
{
    s_manual_trigger.store(true);
    if (s_ota_task) xTaskNotifyGive(s_ota_task);
}

void ota_updater_check_silent(void)
{
    s_silent_trigger.store(true);
    if (s_ota_task) xTaskNotifyGive(s_ota_task);
}
