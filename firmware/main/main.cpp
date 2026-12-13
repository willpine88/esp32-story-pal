/* SPDX-License-Identifier: Apache-2.0
 * ESP32 Story Pal v0.1.0 — Waveshare ESP32-S3-Touch-LCD-1.85B. */
#include "app_state.h"
#include "audio_hw.h"
#include "audio_player.h"
#include "battery_mgr.h"
#include "bsp/esp-bsp.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "mission_mgr.h"
#include "net_client.h"
#include "nvs_flash.h"
#include "ota_updater.h"
#include "power_mgr.h"
#include "time_of_day.h"
#include "ui.h"
#include "voice_vad.h"

static const char *TAG = "story_pal";

extern "C" void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* Initialize in-memory state + NVS config, inspect reset reason & RTC breadcrumbs,
     * and handle silent periodic deep-sleep timer checks BEFORE releasing sleep GPIO holds
     * or starting audio/LCD (zero screen flash on periodic safety wakes). */
    app_state_init();
    power_mgr_early_boot_init();
    power_mgr_release_sleep_holds();

    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *desc = esp_app_get_description();
    ESP_LOGI(TAG, "=== ESP32 Story Pal v%s (IDF %s) ===", desc->version, desc->idf_ver);
    ESP_LOGI(TAG, "Running partition: %s (offset=0x%lx size=0x%lx)",
             running ? running->label : "unknown",
             running ? (unsigned long)running->address : 0UL,
             running ? (unsigned long)running->size : 0UL);
    ESP_LOGI(TAG, "Free heap: internal=%u KB, PSRAM=%u KB",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

    time_of_day_init();
    audio_hw_init();
    audio_hw_mic_selftest();
    audio_player_init();
    voice_vad_init();

    ESP_ERROR_CHECK(bsp_display_start() ? ESP_OK : ESP_FAIL);
    power_mgr_early_boot_guard();
    if (bsp_display_lock(UINT32_MAX)) {
        ui_init();
        bsp_display_unlock();
    }
    ESP_ERROR_CHECK(bsp_display_show());

    battery_mgr_start();
    net_client_start();
    mission_mgr_start();
    ota_updater_init();
    power_mgr_start();

    ESP_LOGI(TAG, "Startup complete (free PSRAM=%u KB)",
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
}
