/* SPDX-License-Identifier: Apache-2.0
 * ESP32-S3 power manager for Bé Thỏ (Waveshare ESP32-S3-Touch-LCD-1.85B).
 *
 * Hardware notes:
 *  - Waveshare 1.85B BSP exposes no software power-cut latch GPIO; "Tắt nguồn" uses
 *    ESP32-S3 Deep Sleep with LCD SLPIN + BL held LOW + PA held LOW + Wi-Fi off,
 *    waking only on BOOT (GPIO0 active-low) or physical reset/PWR cycle.
 *  - "Ngủ" uses ESP32-S3 Light Sleep with LCD SLPIN + BL off + PA off + Wi-Fi stopped,
 *    waking on CST816S touch INT (GPIO4 active-low) or BOOT (GPIO0 active-low) with
 *    fast (<150 ms) UI resume and background Wi-Fi reconnect, plus a 5-min silent timer
 *    check to guard against battery over-discharge while sleeping.
 */
#include "power_mgr.h"

#include <atomic>
#include <stdio.h>
#include <string.h>
#include "app_state.h"
#include "audio_hw.h"
#include "audio_player.h"
#include "battery_policy.h"
#include "bsp/esp-bsp.h"
#include "driver/gpio.h"
#include "driver/rtc_io.h"
#include "esp_log.h"
#include "esp_pm.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "net_client.h"
#include "power_policy.h"
#include "sdkconfig.h"

static const char *TAG = "power_mgr";

namespace {

enum RtcSleepReason : uint32_t {
    kRtcReasonNone = 0,
    kRtcReasonManualOff = 0x504F4646U,   /* 'POFF' */
    kRtcReasonCriticalOff = 0x43524954U, /* 'CRIT' */
};

RTC_DATA_ATTR uint32_t s_rtc_sleep_reason = kRtcReasonNone;

enum PowerReqKind {
    REQ_NONE = 0,
    REQ_SLEEP,
    REQ_SLEEP_TEST,
    REQ_POWEROFF,
    REQ_CRITICAL_OFF,
};

TaskHandle_t s_power_task = nullptr;
std::atomic<int> s_req_kind{REQ_NONE};
std::atomic<int> s_req_test_sec{10};
char s_req_reason[32] = {};
bool s_woke_from_deep_sleep = false;

#if CONFIG_PM_ENABLE
esp_pm_lock_handle_t s_cpu_max_lock = nullptr;
bool s_cpu_max_held = false;
#endif
bool s_modem_sleep_active = false;
int64_t s_last_activity_us = 0;

/* Pending wake report to deliver as soon as Wi-Fi reconnects */
bool s_pending_wake_report = false;
char s_pending_wake_reason[32] = {};
int s_pending_sleep_dur_sec = 0;
int s_pending_sleep_avg_ma = 0;

void set_high_perf_locked(bool high_perf)
{
#if CONFIG_PM_ENABLE
    if (s_cpu_max_lock) {
        if (high_perf && !s_cpu_max_held) {
            esp_pm_lock_acquire(s_cpu_max_lock);
            s_cpu_max_held = true;
        } else if (!high_perf && s_cpu_max_held) {
            esp_pm_lock_release(s_cpu_max_lock);
            s_cpu_max_held = false;
        }
    }
#endif
    bool want_modem = !high_perf;
    if (want_modem != s_modem_sleep_active) {
        if (net_client_set_modem_sleep(want_modem)) {
            s_modem_sleep_active = want_modem;
            ESP_LOGI(TAG, "Power profile -> %s (CPU %s, Wi-Fi %s)",
                     high_perf ? "HIGH_PERF" : "BATTERY_SAVE",
                     high_perf ? "240MHz" : "DFS 80..240MHz",
                     want_modem ? "MIN_MODEM" : "PS_NONE");
        }
    }
}

void wait_pins_released(bool check_touch, int max_ms)
{
    int waited = 0;
    while (waited < max_ms) {
        bool boot_low = (gpio_get_level(BSP_BUTTON_BOOT) == 0);
        bool touch_low = check_touch && (gpio_get_level(BSP_TOUCH_INT) == 0);
        if (!boot_low && !touch_low) break;
        vTaskDelay(pdMS_TO_TICKS(40));
        waited += 40;
    }
    vTaskDelay(pdMS_TO_TICKS(80));
}

bool read_quick_battery(battery_state_t *out)
{
    if (!out) return false;
    bsp_battery_data_t raw = {};
    if (bsp_battery_get_data(&raw) != ESP_OK) return false;
    battery_policy_ctx_t tmp;
    battery_policy_init(&tmp);
    battery_raw_sample_t s = {};
    s.gauge_ok = true;
    s.present = raw.present;
    s.initialized = raw.initialized;
    s.raw_percent = (int)raw.percent;
    s.voltage_mv = (int)raw.voltage_mv;
    s.current_ma = (int)raw.current_ma;
    s.average_current_ma = (int)raw.average_current_ma;
    s.remaining_mah = (int)raw.remaining_mah;
    s.full_mah = (int)raw.full_mah;
    s.design_mah = (int)raw.design_mah;
    s.battery_status = raw.battery_status;
    s.time_to_empty_min = raw.time_to_empty_min == 0xFFFF ? -1 : (int)raw.time_to_empty_min;
    s.time_to_full_min = raw.time_to_full_min == 0xFFFF ? -1 : (int)raw.time_to_full_min;
    s.temperature_c = raw.temperature_c;
    s.now_us = esp_timer_get_time();
    battery_policy_ingest(&tmp, &s);
    *out = tmp.state;
    return tmp.state.valid;
}

void enter_deep_sleep_poweroff(const char *reason, bool is_critical)
{
    ESP_LOGW(TAG, "Entering deepest sleep (Tắt nguồn, reason=%s, critical=%d)",
             reason ? reason : "-", is_critical ? 1 : 0);

    power_state_t pwr = {};
    app_state_get_power(&pwr);
    pwr.mode = POWER_MODE_OFF;
    pwr.transition_kind = is_critical ? POWER_TRANSITION_CRITICAL_OFF : POWER_TRANSITION_POWEROFF;
    app_state_set_power(&pwr);
    app_state_set_mode(APP_MODE_POWER_TRANSITION);

    /* Let the goodbye / critical animation show briefly while flushing state. */
    app_state_flush_nvs();
    if (net_client_is_wifi_ready()) {
        net_client_post_power_event(is_critical ? "critical_poweroff" : "poweroff",
                                    "off", reason ? reason : "manual", 0, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(1200));

    audio_player_stop_sync();
    gpio_set_direction(BSP_AUDIO_PA, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_AUDIO_PA, 0);

    /* Do NOT hold bsp_display_lock() here: bsp_display_sleep(true) pauses LVGL,
     * puts ST77916 into DISPOFF+SLPIN, frees SPI2, and holds LCD pins cleanly. */
    if (bsp_display_sleep(true) != ESP_OK) {
        bsp_display_backlight_off();
    }

    net_client_suspend_for_sleep();

    /* Hold PA, backlight, and touch RST LOW during deep sleep to minimize leakage
     * (deep sleep wakes only on BOOT GPIO0, so touch stays in reset). */
    gpio_hold_dis(BSP_TOUCH_RST);
    gpio_set_direction(BSP_TOUCH_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_TOUCH_RST, 0);
    gpio_hold_en(BSP_TOUCH_RST);

    gpio_set_level(BSP_AUDIO_PA, 0);
    gpio_hold_en(BSP_AUDIO_PA);
    gpio_hold_dis(BSP_LCD_BACKLIGHT);
    gpio_set_direction(BSP_LCD_BACKLIGHT, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_LCD_BACKLIGHT, 0);
    gpio_hold_en(BSP_LCD_BACKLIGHT);

    wait_pins_released(false, 2000);

    s_rtc_sleep_reason = is_critical ? kRtcReasonCriticalOff : kRtcReasonManualOff;

    /* Wake ONLY on BOOT button (GPIO0, active-low) or physical reset/PWR cycle. */
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    rtc_gpio_init(BSP_BUTTON_BOOT);
    rtc_gpio_set_direction(BSP_BUTTON_BOOT, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(BSP_BUTTON_BOOT);
    rtc_gpio_pulldown_dis(BSP_BUTTON_BOOT);
    esp_sleep_enable_ext0_wakeup(BSP_BUTTON_BOOT, 0);

    ESP_LOGI(TAG, "esp_deep_sleep_start() now (wake: BOOT GPIO0)");
    vTaskDelay(pdMS_TO_TICKS(30));
    esp_deep_sleep_start();
}

void enter_light_sleep_loop(const char *reason, int debug_timer_sec)
{
    ESP_LOGI(TAG, "Entering Light Sleep (Ngủ, reason=%s, debug_timer=%ds)",
             reason ? reason : "-", debug_timer_sec);

    power_state_t pwr = {};
    app_state_get_power(&pwr);
    pwr.mode = POWER_MODE_SLEEPING;
    pwr.transition_kind = POWER_TRANSITION_SLEEP;
    app_state_set_power(&pwr);
    app_state_set_mode(APP_MODE_POWER_TRANSITION);

    app_state_flush_nvs();
    if (net_client_is_wifi_ready()) {
        net_client_post_power_event("sleep", "sleeping", reason ? reason : "manual", 0, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(debug_timer_sec > 0 ? 450 : 1100));

    audio_player_stop_sync();
    gpio_set_direction(BSP_AUDIO_PA, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_AUDIO_PA, 0);
    gpio_hold_en(BSP_AUDIO_PA);

    /* Tear down LCD/QSPI/LVGL cleanly without holding bsp_display_lock(). */
    esp_err_t sleep_disp_err = bsp_display_sleep(true);
    if (sleep_disp_err != ESP_OK) {
        ESP_LOGW(TAG, "bsp_display_sleep(true) returned %s", esp_err_to_name(sleep_disp_err));
    }
    net_client_suspend_for_sleep();

    /* Disable CPU GPIO interrupt on BSP_TOUCH_INT before switching it to LOW_LEVEL
     * wakeup (prevents level-triggered ISR storms; restored to NEGEDGE on wake). */
    gpio_intr_disable(BSP_TOUCH_INT);
    gpio_set_direction(BSP_BUTTON_BOOT, GPIO_MODE_INPUT);
    gpio_set_pull_mode(BSP_BUTTON_BOOT, GPIO_PULLUP_ONLY);
    gpio_set_direction(BSP_TOUCH_INT, GPIO_MODE_INPUT);
    gpio_set_pull_mode(BSP_TOUCH_INT, GPIO_PULLUP_ONLY);

    wait_pins_released(true, 1500);

    int64_t sleep_started_us = esp_timer_get_time();
    int measured_sleep_ma = 0;
    const char *wake_reason = "touch";
    bool escalate_critical = false;

    while (true) {
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
        gpio_wakeup_enable(BSP_BUTTON_BOOT, GPIO_INTR_LOW_LEVEL);
        gpio_wakeup_enable(BSP_TOUCH_INT, GPIO_INTR_LOW_LEVEL);
        esp_sleep_enable_gpio_wakeup();
        /* Normal sleep checks battery every 5 min; debug sleep-test wakes after debug_timer_sec. */
        uint64_t timer_us = (debug_timer_sec > 0)
                                ? (uint64_t)debug_timer_sec * 1000000ULL
                                : 300ULL * 1000000ULL;
        esp_sleep_enable_timer_wakeup(timer_us);

        esp_err_t err = esp_light_sleep_start();
        esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_light_sleep_start returned %s", esp_err_to_name(err));
            wake_reason = "error";
            break;
        }

        /* Read BQ27220 right upon wake (before Wi-Fi/LCD turn on) to capture sleep current! */
        battery_state_t bchk = {};
        if (read_quick_battery(&bchk)) {
            measured_sleep_ma = bchk.average_current_ma;
            app_state_set_battery(&bchk);
            if (power_policy_is_critical_cutoff(&bchk)) {
                ESP_LOGW(TAG, "Battery hit critical during sleep (%d%%, %dmV) -> deep sleep cutoff",
                         bchk.percent, bchk.voltage_mv);
                escalate_critical = true;
                break;
            }
        }

        if (cause == ESP_SLEEP_WAKEUP_TIMER) {
            if (debug_timer_sec > 0) {
                wake_reason = "debug_timer";
                break;
            }
            /* Silent periodic battery check passed; stay asleep with LCD/Wi-Fi off. */
            continue;
        }

        wake_reason = (gpio_get_level(BSP_BUTTON_BOOT) == 0) ? "boot_btn" : "touch";
        break;
    }

    int sleep_dur_sec = (int)((esp_timer_get_time() - sleep_started_us) / 1000000LL);
    gpio_wakeup_disable(BSP_BUTTON_BOOT);
    gpio_wakeup_disable(BSP_TOUCH_INT);
    gpio_hold_dis(BSP_AUDIO_PA);
    gpio_set_direction(BSP_AUDIO_PA, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_AUDIO_PA, 0);

    if (escalate_critical) {
        enter_deep_sleep_poweroff("critical_in_sleep", true);
        return;
    }

    /* Update app state to IDLE BEFORE resuming LVGL so ui_tick() renders the Home face
     * while the backlight is still held dark, then turns backlight on after QSPI drain. */
    pwr.mode = POWER_MODE_AWAKE;
    pwr.transition_kind = POWER_TRANSITION_NONE;
    pwr.last_sleep_avg_ma = measured_sleep_ma;
    app_state_set_power(&pwr);
    app_state_set_mode(APP_MODE_IDLE);
    app_state_touch_activity();
    s_last_activity_us = esp_timer_get_time();

    battery_state_t bat_now;
    app_state_get_battery(&bat_now);
    int wake_bright = power_policy_is_on_battery(&bat_now) ? 55 : 88;
    esp_err_t wake_disp_err = bsp_display_wake_and_show(wake_bright);
    bsp_display_wake_diag_t diag = {};
    bsp_display_get_wake_diag(&diag);

    ESP_LOGI(TAG, "Woke from Light Sleep (%s) after %ds (sleep avg=%dmA, disp=%s, id_ok=%d, flush=%d, touch=%d)",
             wake_reason, sleep_dur_sec, measured_sleep_ma,
             esp_err_to_name(wake_disp_err), (int)diag.panel_id_ok,
             (int)diag.flush_ok, (int)diag.touch_ok);

    /* Pack compact wake + display/touch self-test summary into <=31-char backend reason. */
    snprintf(s_pending_wake_reason, sizeof(s_pending_wake_reason), "%s:d%d%d%d%d,t%d",
             wake_reason,
             diag.panel_id_ok ? 1 : 0,
             diag.panel_reinit_ok ? 1 : 0,
             diag.flush_ok ? 1 : 0,
             diag.backlight_ok ? 1 : 0,
             diag.touch_ok ? 1 : 0);
    s_pending_sleep_dur_sec = sleep_dur_sec;
    s_pending_sleep_avg_ma = measured_sleep_ma;
    s_pending_wake_report = true;
    net_client_resume_from_sleep();
}

void power_mgr_task(void *)
{
    s_last_activity_us = esp_timer_get_time();
    if (s_woke_from_deep_sleep) {
        utf8_copy(s_pending_wake_reason, sizeof(s_pending_wake_reason), "boot_from_off");
        s_pending_sleep_dur_sec = 0;
        s_pending_sleep_avg_ma = 0;
        s_pending_wake_report = true;
    }

    int crit_consecutive = 0;
    power_mode_t last_reported_pm = POWER_MODE_AWAKE;

    while (true) {
        /* 1. Handle explicit manual Sleep / Power Off / Debug Sleep-Test requests immediately. */
        int req = s_req_kind.exchange(REQ_NONE);
        if (req == REQ_SLEEP) {
            enter_light_sleep_loop(s_req_reason[0] ? s_req_reason : "manual", 0);
            continue;
        }
        if (req == REQ_SLEEP_TEST) {
            int sec = s_req_test_sec.load();
            if (sec < 5) sec = 5;
            if (sec > 60) sec = 60;
            enter_light_sleep_loop("debug_test", sec);
            continue;
        }
        if (req == REQ_POWEROFF || req == REQ_CRITICAL_OFF) {
            enter_deep_sleep_poweroff(s_req_reason[0] ? s_req_reason : "manual",
                                      req == REQ_CRITICAL_OFF);
            continue;
        }

        /* 2. Deliver pending wake event once Wi-Fi reconnects. */
        if (s_pending_wake_report && net_client_is_wifi_ready()) {
            if (net_client_post_power_event("wake", "awake", s_pending_wake_reason,
                                            s_pending_sleep_dur_sec, s_pending_sleep_avg_ma)) {
                s_pending_wake_report = false;
            }
        }

        /* 3. Evaluate continuous battery power-saving & protection policy. */
        auto *snap = (app_state_snapshot_t *)heap_caps_malloc(
            sizeof(app_state_snapshot_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (snap) {
            app_state_get(snap);
            int64_t now_us = esp_timer_get_time();
            bool audio_active = audio_player_is_active();

            sleep_activity_t act = {};
            act.mode = snap->mode;
            act.audio_active = audio_active;
            act.active_task = snap->active_run.active;
            act.pending_task = snap->pending_run.pending;
            act.switch_confirm_open = snap->story_turn.switch_confirm_open;

            /* Any touch or busy state resets the battery inactivity clock. */
            if (snap->last_touch_us > s_last_activity_us) {
                s_last_activity_us = snap->last_touch_us;
            }
            if (sleep_policy_is_busy(&act)) {
                s_last_activity_us = now_us;
            }

            power_policy_eval_t ev = power_policy_eval(
                &snap->battery, &act, now_us, s_last_activity_us,
                snap->cfg.battery_dim_minutes, snap->cfg.battery_sleep_minutes);

            set_high_perf_locked(ev.want_high_perf);

            power_state_t pwr = snap->power;
            pwr.mode = ev.power_mode;
            pwr.on_battery = ev.on_battery;
            pwr.low_fps_idle = ev.want_low_fps;
            pwr.wifi_modem_sleep = ev.want_modem_sleep;
            app_state_set_power(&pwr);

            if (ev.power_mode == POWER_MODE_DIM && last_reported_pm != POWER_MODE_DIM) {
                ESP_LOGI(TAG, "Battery inactivity dim active (%d min idle)",
                         snap->cfg.battery_dim_minutes);
                if (net_client_is_wifi_ready()) {
                    net_client_post_power_event("dim", "dim", "inactivity", 0, 0);
                }
            }
            last_reported_pm = ev.power_mode;

            bool want_crit_off = ev.should_critical_off;
            bool want_auto_sleep = ev.should_auto_sleep;
            int bat_pct = snap->battery.percent;
            int bat_mv = snap->battery.voltage_mv;
            heap_caps_free(snap);

            /* Require 2 consecutive ticks (~1 s) of critical reading to avoid transient spikes. */
            if (want_crit_off) {
                crit_consecutive++;
                if (crit_consecutive >= 2) {
                    ESP_LOGW(TAG, "Critical battery protection triggered (%d%%, %dmV)",
                             bat_pct, bat_mv);
                    enter_deep_sleep_poweroff("critical_battery", true);
                    continue;
                }
            } else {
                crit_consecutive = 0;
            }

            if (want_auto_sleep) {
                enter_light_sleep_loop("inactivity", 0);
                continue;
            }
        }

        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(500));
    }
}

} // namespace

void power_mgr_release_sleep_holds(void)
{
    /* Release all RTC GPIO holds that may persist across deep sleep before any
     * audio, LCD, or touch driver configures these pins. */
    gpio_hold_dis(BSP_AUDIO_PA);
    gpio_hold_dis(BSP_LCD_BACKLIGHT);
    gpio_hold_dis(BSP_LCD_RST);
    gpio_hold_dis(BSP_LCD_CS);
    gpio_hold_dis(BSP_TOUCH_RST);
    rtc_gpio_deinit(BSP_BUTTON_BOOT);
}

void power_mgr_early_boot_guard(void)
{
    power_mgr_release_sleep_holds();

    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    if (cause == ESP_SLEEP_WAKEUP_UNDEFINED) {
        s_rtc_sleep_reason = kRtcReasonNone;
        return;
    }

    s_woke_from_deep_sleep = true;
    ESP_LOGI(TAG, "Woke from deep sleep (cause=%d, reason=0x%08lx)",
             (int)cause, (unsigned long)s_rtc_sleep_reason);

    if (s_rtc_sleep_reason != kRtcReasonCriticalOff) {
        s_rtc_sleep_reason = kRtcReasonNone;
        return;
    }

    /* Critical-battery wake lockout: refuse full boot unless charging or above threshold. */
    device_config_t cfg_boot;
    app_state_get_config(&cfg_boot);
    if (cfg_boot.battery_capacity_mah >= BSP_BATTERY_MIN_CAPACITY_MAH &&
        cfg_boot.battery_capacity_mah <= BSP_BATTERY_MAX_CAPACITY_MAH) {
        bsp_battery_set_design_capacity((uint16_t)cfg_boot.battery_capacity_mah);
    }
    if (bsp_battery_init() == ESP_OK) {
        battery_state_t bat = {};
        if (read_quick_battery(&bat) && power_policy_should_refuse_wake(&bat)) {
            ESP_LOGW(TAG, "Refusing full wake: battery still critical (%d%%, %dmV, usb=%d)",
                     bat.percent, bat.voltage_mv, bat.usb_present ? 1 : 0);
            if (bsp_display_lock(2000)) {
                lv_obj_t *scr = lv_screen_active();
                lv_obj_set_style_bg_color(scr, lv_color_hex(0x2B2338), 0);
                lv_obj_t *lbl = lv_label_create(scr);
                lv_label_set_text(lbl, "Pin can!\nCam sac cho Tho nhe!");
                lv_obj_set_style_text_color(lbl, lv_color_hex(0xF3A8A8), 0);
                lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
                lv_obj_center(lbl);
                bsp_display_unlock();
            }
            bsp_display_show();
            bsp_display_brightness_set(15);
            vTaskDelay(pdMS_TO_TICKS(2500));

            /* Call without bsp_display_lock() held. */
            bsp_display_sleep(true);
            gpio_hold_dis(BSP_TOUCH_RST);
            gpio_set_direction(BSP_TOUCH_RST, GPIO_MODE_OUTPUT);
            gpio_set_level(BSP_TOUCH_RST, 0);
            gpio_hold_en(BSP_TOUCH_RST);
            gpio_set_direction(BSP_AUDIO_PA, GPIO_MODE_OUTPUT);
            gpio_set_level(BSP_AUDIO_PA, 0);
            gpio_hold_en(BSP_AUDIO_PA);
            gpio_hold_dis(BSP_LCD_BACKLIGHT);
            gpio_set_direction(BSP_LCD_BACKLIGHT, GPIO_MODE_OUTPUT);
            gpio_set_level(BSP_LCD_BACKLIGHT, 0);
            gpio_hold_en(BSP_LCD_BACKLIGHT);
            wait_pins_released(false, 1500);
            esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
            rtc_gpio_init(BSP_BUTTON_BOOT);
            rtc_gpio_set_direction(BSP_BUTTON_BOOT, RTC_GPIO_MODE_INPUT_ONLY);
            rtc_gpio_pullup_en(BSP_BUTTON_BOOT);
            rtc_gpio_pulldown_dis(BSP_BUTTON_BOOT);
            esp_sleep_enable_ext0_wakeup(BSP_BUTTON_BOOT, 0);
            esp_deep_sleep_start();
        }
    }
    s_rtc_sleep_reason = kRtcReasonNone;
}

void power_mgr_start(void)
{
#if CONFIG_PM_ENABLE
    esp_pm_config_t pm_cfg = {};
    pm_cfg.max_freq_mhz = 240;
    pm_cfg.min_freq_mhz = 80; /* Keep APB/PSRAM/LEDC stable at 80 MHz */
    pm_cfg.light_sleep_enable = false;
    esp_err_t pm_err = esp_pm_configure(&pm_cfg);
    if (pm_err == ESP_OK) {
        esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "sp_high_perf", &s_cpu_max_lock);
        if (s_cpu_max_lock) {
            esp_pm_lock_acquire(s_cpu_max_lock);
            s_cpu_max_held = true;
        }
        ESP_LOGI(TAG, "CPU DFS configured: 80..240 MHz (APB locked at 80 MHz)");
    } else {
        ESP_LOGW(TAG, "esp_pm_configure failed: %s", esp_err_to_name(pm_err));
    }
#endif
    xTaskCreatePinnedToCore(power_mgr_task, "power_mgr", 6144, nullptr, 3, &s_power_task, 1);
}

void power_mgr_request_sleep(const char *reason)
{
    utf8_copy(s_req_reason, sizeof(s_req_reason), reason ? reason : "manual");
    s_req_kind.store(REQ_SLEEP);
    if (s_power_task) xTaskNotifyGive(s_power_task);
}

bool power_mgr_request_sleep_test(int wake_sec)
{
    app_mode_t m = app_state_get_mode();
    if (m == APP_MODE_PLAYING || m == APP_MODE_LISTENING || m == APP_MODE_THINKING ||
        m == APP_MODE_OTA || m == APP_MODE_POWER_TRANSITION || audio_player_is_active()) {
        return false;
    }
    if (wake_sec < 5) wake_sec = 5;
    if (wake_sec > 60) wake_sec = 60;
    s_req_test_sec.store(wake_sec);
    utf8_copy(s_req_reason, sizeof(s_req_reason), "debug_test");
    s_req_kind.store(REQ_SLEEP_TEST);
    if (s_power_task) xTaskNotifyGive(s_power_task);
    return true;
}

void power_mgr_request_poweroff(const char *reason, bool is_critical)
{
    utf8_copy(s_req_reason, sizeof(s_req_reason), reason ? reason : "manual");
    s_req_kind.store(is_critical ? REQ_CRITICAL_OFF : REQ_POWEROFF);
    if (s_power_task) xTaskNotifyGive(s_power_task);
}

void power_mgr_boost_now(void)
{
    s_last_activity_us = esp_timer_get_time();
    set_high_perf_locked(true);
    if (s_power_task) xTaskNotifyGive(s_power_task);
}
