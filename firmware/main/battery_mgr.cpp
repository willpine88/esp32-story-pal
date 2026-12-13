/* SPDX-License-Identifier: Apache-2.0
 * BQ27220 fuel-gauge monitor on shared I2C bus (SCL=GPIO10, SDA=GPIO11, addr=0x55).
 * Polls every 15s using the thread-safe Waveshare BSP driver, smooths SOC, handles USB-only
 * (no battery), speaks once on low battery when idle, and guards against brownout on critical. */
#include "battery_mgr.h"

#include <stdio.h>
#include "app_state.h"
#include "audio_hw.h"
#include "audio_player.h"
#include "battery_policy.h"
#include "bsp/esp-bsp.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net_client.h"

static const char *TAG = "battery_mgr";

namespace {

constexpr uint32_t kPollIntervalMs = 15000;
constexpr uint32_t kStartupRetryMs = 3000;
constexpr int kMaxStartupRetries = 3;

battery_policy_ctx_t s_ctx;

void play_low_battery_prompt(void)
{
    device_config_t cfg;
    app_state_get_config(&cfg);
    app_state_set_notice("Thỏ sắp hết pin rồi, cắm sạc nhé!", 6000);
    if (net_client_is_wifi_ready() && cfg.low_battery_tts_url[0]) {
        ESP_LOGI(TAG, "Speaking low-battery reminder via TTS: %s", cfg.low_battery_tts_url);
        audio_player_play_sequence(cfg.low_battery_tts_url, "", "", "", false);
    } else {
        ESP_LOGI(TAG, "Playing low-battery reminder chime (offline or TTS URL unavailable)");
        audio_hw_play_chime_encourage(app_state_get_volume());
    }
}

void battery_task(void *)
{
    battery_policy_init(&s_ctx);

    /* Give display/touch startup a moment before probing the shared I2C bus. */
    vTaskDelay(pdMS_TO_TICKS(1500));

    bool gauge_inited = false;
    int init_attempts = 0;
    int consecutive_errors = 0;
    int applied_cap_mah = 0;
    battery_level_t last_logged_level = BATTERY_LEVEL_UNKNOWN;
    int last_logged_pct = -99;
    int64_t last_log_us = 0;

    while (true) {
        int64_t now_us = esp_timer_get_time();

        device_config_t cfg_cur;
        app_state_get_config(&cfg_cur);
        int want_cap = cfg_cur.battery_capacity_mah;
        if (want_cap < BSP_BATTERY_MIN_CAPACITY_MAH || want_cap > BSP_BATTERY_MAX_CAPACITY_MAH) {
            want_cap = BSP_BATTERY_DEFAULT_CAPACITY_MAH;
        }
        if (want_cap != applied_cap_mah) {
            if (bsp_battery_set_design_capacity((uint16_t)want_cap) == ESP_OK) {
                bool was_inited = gauge_inited;
                applied_cap_mah = want_cap;
                gauge_inited = false;
                if (was_inited) {
                    /* Reset SOC smoother so the new capacity profile takes effect immediately. */
                    battery_policy_init(&s_ctx);
                    ESP_LOGI(TAG, "Re-programming BQ27220 for updated battery capacity: %d mAh", want_cap);
                }
            }
        }

        if (!gauge_inited) {
            esp_err_t init_err = bsp_battery_init();
            init_attempts++;
            if (init_err == ESP_OK) {
                gauge_inited = true;
                ESP_LOGI(TAG, "BQ27220 initialized on shared I2C bus (0x55, target=%d mAh)", applied_cap_mah);
            } else {
                ESP_LOGW(TAG, "BQ27220 init attempt %d failed: %s",
                         init_attempts, esp_err_to_name(init_err));
                if (init_attempts >= kMaxStartupRetries) {
                    /* Treat as USB-only / no battery if gauge does not respond on I2C. */
                    battery_raw_sample_t absent = {};
                    absent.gauge_ok = false;
                    absent.present = false;
                    absent.now_us = now_us;
                    battery_policy_ingest(&s_ctx, &absent);
                    app_state_set_battery(&s_ctx.state);
                    ESP_LOGI(TAG, "No BQ27220 battery detected -> USB-only mode");
                }
                vTaskDelay(pdMS_TO_TICKS(init_attempts < kMaxStartupRetries ? kStartupRetryMs : kPollIntervalMs));
                continue;
            }
        }

        bsp_battery_data_t raw = {};
        esp_err_t err = bsp_battery_get_data(&raw);
        if (err == ESP_OK) {
            consecutive_errors = 0;
            battery_raw_sample_t sample = {};
            sample.gauge_ok = true;
            sample.present = raw.present;
            sample.initialized = raw.initialized;
            sample.raw_percent = (int)raw.percent;
            sample.voltage_mv = (int)raw.voltage_mv;
            sample.current_ma = (int)raw.current_ma;
            sample.average_current_ma = (int)raw.average_current_ma;
            sample.remaining_mah = (int)raw.remaining_mah;
            sample.full_mah = (int)raw.full_mah;
            sample.design_mah = (int)raw.design_mah;
            sample.battery_status = raw.battery_status;
            sample.time_to_empty_min = raw.time_to_empty_min == 0xFFFF ? -1 : (int)raw.time_to_empty_min;
            sample.time_to_full_min = raw.time_to_full_min == 0xFFFF ? -1 : (int)raw.time_to_full_min;
            sample.temperature_c = raw.temperature_c;
            sample.now_us = now_us;

            battery_policy_ingest(&s_ctx, &sample);
            app_state_set_battery(&s_ctx.state);

            const battery_state_t &st = s_ctx.state;
            bool should_log = (st.level != last_logged_level) ||
                              (abs(st.percent - last_logged_pct) >= 2) ||
                              (now_us - last_log_us >= 120LL * 1000000LL);
            if (should_log && st.valid) {
                last_logged_level = st.level;
                last_logged_pct = st.percent;
                last_log_us = now_us;
                if (st.present) {
                    ESP_LOGI(TAG, "Battery: %d%% (raw=%d%%) %dmV avg=%dmA cur=%dmA cap=%d/%d/%dmAh state=%s usb=%d tte=%dm ttf=%dm T=%.1fC flags=0x%04x",
                             st.percent, st.raw_percent, st.voltage_mv, st.average_current_ma,
                             st.current_ma, st.remaining_mah, st.full_mah, st.design_mah,
                             battery_level_name(st.level), st.usb_present ? 1 : 0,
                             st.time_to_empty_min, st.time_to_full_min, st.temperature_c,
                             (unsigned)raw.battery_status);
                } else {
                    ESP_LOGI(TAG, "Battery: not present (USB only, flags=0x%04x)", (unsigned)raw.battery_status);
                }
            }
        } else if (err == ESP_ERR_NOT_FINISHED) {
            ESP_LOGW(TAG, "BQ27220 profile needs re-init (gauge reset?), reinitializing...");
            gauge_inited = false;
            vTaskDelay(pdMS_TO_TICKS(kStartupRetryMs));
            continue;
        } else {
            consecutive_errors++;
            if (consecutive_errors == 1 || consecutive_errors % 4 == 0) {
                ESP_LOGW(TAG, "BQ27220 read error (%d): %s", consecutive_errors, esp_err_to_name(err));
            }
            if (consecutive_errors >= 4) {
                /* Gauge vanished (e.g., battery disconnected while on USB). */
                battery_raw_sample_t absent = {};
                absent.gauge_ok = false;
                absent.present = false;
                absent.now_us = now_us;
                battery_policy_ingest(&s_ctx, &absent);
                app_state_set_battery(&s_ctx.state);
                gauge_inited = false;
            }
        }

        /* Evaluate low/critical actions cleanly without ever interrupting a story for normal/low levels. */
        app_mode_t cur_mode = app_state_get_mode();
        bool audio_active = audio_player_is_active();
        battery_policy_actions_t act = battery_policy_eval_actions(&s_ctx, cur_mode, audio_active);

        if (act.should_save_state) {
            ESP_LOGW(TAG, "Critical battery (%d%%, %dmV) -> flushing NVS state for brownout safety",
                     s_ctx.state.percent, s_ctx.state.voltage_mv);
            app_state_flush_nvs();
        }
        if (act.should_stop_story_brownout) {
            ESP_LOGW(TAG, "Severe battery critical (%d%%, %dmV) -> stopping story gracefully to avoid brownout",
                     s_ctx.state.percent, s_ctx.state.voltage_mv);
            audio_player_stop_async();
            app_state_set_play_info("", "", false, 0);
            app_state_set_mode(APP_MODE_IDLE);
            app_state_set_notice("Pin quá yếu! Cắm sạc cho Thỏ nhé!", 8000);
        } else if (act.should_show_critical_notice) {
            app_state_set_notice("Pin rất yếu (<8%)! Cắm sạc cho Thỏ nhé!", 7000);
        }
        if (act.should_speak_low) {
            play_low_battery_prompt();
        }

        vTaskDelay(pdMS_TO_TICKS(kPollIntervalMs));
    }
}

} // namespace

void battery_mgr_start(void)
{
    xTaskCreatePinnedToCore(battery_task, "battery_mgr", 4096, nullptr, 2, nullptr, 1);
}

bool battery_mgr_is_critical(void)
{
    battery_state_t st;
    app_state_get_battery(&st);
    return st.valid && st.present && !st.usb_present && st.level == BATTERY_LEVEL_CRITICAL;
}

bool battery_mgr_is_safe_for_ota(void)
{
    battery_state_t st;
    app_state_get_battery(&st);
    if (!st.valid || !st.present || st.usb_present || st.charging || st.charge_done) {
        return true;
    }
    return st.percent >= BATTERY_OTA_MIN_PCT;
}
