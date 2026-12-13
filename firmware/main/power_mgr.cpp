/* SPDX-License-Identifier: Apache-2.0
 * ESP32-S3 power manager for Bé Thỏ (Waveshare ESP32-S3-Touch-LCD-1.85B).
 *
 * Hardware notes (verified against ESP32-S3-Touch-LCD-1.85B Rev1.1 schematic):
 *  - Physical PWR button (Key1) connects ONLY to U6 (ECJ23001-4FCBD6) push-button latch IC,
 *    which drives the Q4/Q5 inverter -> PWR_N_EN -> U2 (MP1605GTF-Z 3.3V buck EN).
 *    PWR is NOT wired to any ESP32-S3 GPIO or CHIP_PU (RESET):
 *      * When 3V3 is OFF (U6 OFF), hold PWR ~1-2s to latch 3V3 ON (a quick click does nothing).
 *      * When 3V3 is ON (awake, Light Sleep, or Deep Sleep), short-pressing PWR does nothing and
 *        holding PWR ~2s toggles U6 OFF (cutting 3V3 to 0V, disabling touch & BOOT).
 *      * Plugging USB applies VBUS (~5V) directly onto PWR_N_EN, forcing U2 ON regardless of U6
 *        (without flipping U6's latch state, so unplugging USB while U6 is OFF cuts 3V3).
 *  - "Ngủ" uses ESP32-S3 Light Sleep with LCD SLPIN + BL off + PA off + Wi-Fi stopped, always
 *    arming 3 independent wake sources: CST816S touch INT (GPIO4), BOOT button (GPIO0), and a
 *    5-min periodic RTC timer check to guard battery & refresh wake sources.
 *  - "Tắt nguồn" (manual) uses ESP32-S3 Deep Sleep with LCD SLPIN + BL/PA held LOW + Wi-Fi off,
 *    keeping CST816S in ~20 uA standby (BSP_TOUCH_RST held HIGH) and arming 3 independent wake
 *    sources: BOOT (GPIO0 ext0), CST816S touch INT (GPIO4 ext1 ANY_LOW), and a 45-min silent RTC
 *    timer check. Critical-battery cutoff (<5% or <3.4V) holds touch RST LOW and arms BOOT (ext0)
 *    plus a 30-min silent RTC timer check so attaching USB wakes it cleanly.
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
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "net_client.h"
#include "ota_updater.h"
#include "power_policy.h"
#include "sdkconfig.h"

static const char *TAG = "power_mgr";

namespace {

enum RtcSleepReason : uint32_t {
    kRtcReasonNone = 0,
    kRtcReasonManualOff = 0x504F4646U,   /* 'POFF' */
    kRtcReasonCriticalOff = 0x43524954U, /* 'CRIT' */
    kRtcReasonDebugDeep = 0x44424744U,   /* 'DBGD' */
};

constexpr uint64_t kLightSleepCheckSec = 300ULL;    /* 5 min periodic battery + wake refresh */
constexpr uint64_t kDeepManualCheckSec = 2700ULL;   /* 45 min silent safety wake in manual deep sleep */
constexpr uint64_t kDeepCriticalCheckSec = 1800ULL; /* 30 min silent USB/recovery check in critical off */
constexpr int64_t kPostWakeGuardUs = 1500000LL;     /* 1.5 s debounce after wake to block bounce sleep */

/* Persisted across deep sleep, WDT, panic, brownout, and SW resets (validated by FNV-1a CRC). */
RTC_NOINIT_ATTR power_rtc_breadcrumb_t s_rtc_bc;

enum PowerReqKind {
    REQ_NONE = 0,
    REQ_SLEEP,
    REQ_SLEEP_TEST,
    REQ_DEEP_TEST,
    REQ_POWEROFF,
    REQ_CRITICAL_OFF,
};

TaskHandle_t s_power_task = nullptr;
SemaphoreHandle_t s_pm_mutex = nullptr;
std::atomic<int> s_req_kind{REQ_NONE};
std::atomic<int> s_req_test_sec{10};
std::atomic<bool> s_req_test_force_dim{false};
std::atomic<bool> s_in_sleep_cycle{false};
std::atomic<int64_t> s_wake_guard_until_us{0};
std::atomic<int> s_active_hold_count{0};
std::atomic<int64_t> s_boost_until_us{0};
char s_req_reason[32] = {};

bool s_woke_from_deep_sleep = false;
bool s_critical_lockout_pending = false;
power_boot_diag_t s_boot_diag = {};

#if CONFIG_PM_ENABLE
esp_pm_lock_handle_t s_cpu_max_lock = nullptr;
bool s_cpu_max_held = false;
esp_pm_lock_handle_t s_no_ls_lock = nullptr;
bool s_no_ls_held = false;
bool s_auto_ls_configured = false;
#endif
int s_wifi_ps_applied = -1; /* -1=unset, 0=NONE, 1=MIN, 2=MAX */
int64_t s_last_activity_us = 0;

/* Pending telemetry reports to deliver as soon as Wi-Fi connects */
bool s_pending_boot_report = false;
bool s_pending_wake_report = false;
bool s_pending_wake_ota_check = false;
char s_pending_wake_reason[64] = {};
int s_pending_sleep_dur_sec = 0;
int s_pending_sleep_avg_ma = 0;

const char *wifi_ps_name(int ps)
{
    switch (ps) {
    case POWER_WIFI_PS_MAX: return "MAX_MODEM";
    case POWER_WIFI_PS_MIN: return "MIN_MODEM";
    default:                return "PS_NONE";
    }
}

const char *reset_reason_name(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:   return "POR";
    case ESP_RST_EXT:       return "EXT";
    case ESP_RST_SW:        return "SW";
    case ESP_RST_PANIC:     return "PANIC";
    case ESP_RST_INT_WDT:   return "IWDT";
    case ESP_RST_TASK_WDT:  return "TWDT";
    case ESP_RST_WDT:       return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_SDIO:      return "SDIO";
    case ESP_RST_USB:       return "USB";
    case ESP_RST_JTAG:      return "JTAG";
    default:                return "UNK";
    }
}

const char *wake_cause_name(esp_sleep_wakeup_cause_t c)
{
    switch (c) {
    case ESP_SLEEP_WAKEUP_UNDEFINED: return "UNDEF";
    case ESP_SLEEP_WAKEUP_EXT0:      return "EXT0";
    case ESP_SLEEP_WAKEUP_EXT1:      return "EXT1";
    case ESP_SLEEP_WAKEUP_TIMER:     return "TIMER";
    case ESP_SLEEP_WAKEUP_GPIO:      return "GPIO";
    case ESP_SLEEP_WAKEUP_TOUCHPAD:  return "TOUCH";
    case ESP_SLEEP_WAKEUP_UART:      return "UART";
    default:                         return "OTHER";
    }
}

void wdt_feed_safe(void)
{
#if CONFIG_ESP_TASK_WDT_EN
    esp_task_wdt_reset();
#endif
}

void bc_update_state(power_bc_state_t st, uint32_t wake_mask, bool set_mask, bool inc_sleep_seq)
{
    if (!power_bc_is_valid(&s_rtc_bc)) {
        power_bc_init(&s_rtc_bc);
        s_rtc_bc.boot_count = 1;
    }
    s_rtc_bc.last_state = (uint32_t)st;
    if (set_mask) {
        s_rtc_bc.wake_sources_armed = wake_mask;
        s_boot_diag.last_wake_mask = wake_mask;
    }
    if (inc_sleep_seq) {
        s_rtc_bc.sleep_seq++;
        s_boot_diag.sleep_seq = s_rtc_bc.sleep_seq;
    }
    battery_state_t bat = {};
    app_state_get_battery(&bat);
    if (bat.valid && bat.present) {
        s_rtc_bc.last_bat_pct = bat.percent;
        s_rtc_bc.last_bat_mv = bat.voltage_mv;
    }
    power_bc_seal(&s_rtc_bc);
}

void apply_power_profile(bool high_perf, bool allow_auto_ls, power_wifi_ps_t wifi_ps)
{
    if (s_pm_mutex) xSemaphoreTake(s_pm_mutex, portMAX_DELAY);

    /* Never downgrade while an active voice/HTTP hold or boost grace window is in effect. */
    int64_t now_us = esp_timer_get_time();
    if (s_active_hold_count.load() > 0 || now_us < s_boost_until_us.load()) {
        high_perf = true;
        allow_auto_ls = false;
        wifi_ps = POWER_WIFI_PS_NONE;
    }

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
    if (s_no_ls_lock) {
        bool block_ls = !allow_auto_ls;
        if (block_ls && !s_no_ls_held) {
            esp_pm_lock_acquire(s_no_ls_lock);
            s_no_ls_held = true;
        } else if (!block_ls && s_no_ls_held) {
            esp_pm_lock_release(s_no_ls_lock);
            s_no_ls_held = false;
        }
    }
#endif
    int want_ps = (int)wifi_ps;
    if (want_ps != s_wifi_ps_applied) {
        if (net_client_set_wifi_ps((net_wifi_ps_mode_t)want_ps)) {
            s_wifi_ps_applied = want_ps;
            ESP_LOGI(TAG, "Power profile -> %s (CPU %s, auto_ls=%d, Wi-Fi %s)",
                     high_perf ? "HIGH_PERF" : "BATTERY_SAVE",
                     high_perf ? "240MHz" : "DFS 80..240MHz",
                     allow_auto_ls ? 1 : 0,
                     wifi_ps_name(want_ps));
        }
    }

    if (s_pm_mutex) xSemaphoreGive(s_pm_mutex);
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

void ensure_touch_int_not_stuck_low(void)
{
    if (gpio_get_level(BSP_TOUCH_INT) != 0) return;
    ESP_LOGW(TAG, "BSP_TOUCH_INT stuck LOW before sleep -> pulsing CST816S RST to unstick");
    gpio_hold_dis(BSP_TOUCH_RST);
    gpio_set_direction(BSP_TOUCH_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_TOUCH_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(15));
    gpio_set_level(BSP_TOUCH_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(80));
    gpio_hold_en(BSP_TOUCH_RST);
    wait_pins_released(true, 400);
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

/* Shared low-level Deep Sleep entry used by manual Tắt nguồn, critical cutoff,
 * debug deep-sleep test, and silent periodic RTC timer re-arm. Never returns. */
void enter_deep_sleep_hw(uint32_t rtc_reason, power_bc_state_t bc_state,
                         bool keep_touch_wake, uint64_t timer_sec, bool silent_rearm)
{
    if (!silent_rearm) {
        /* Hold PA and backlight strictly LOW across deep sleep. */
        gpio_hold_dis(BSP_AUDIO_PA);
        gpio_set_direction(BSP_AUDIO_PA, GPIO_MODE_OUTPUT);
        gpio_set_level(BSP_AUDIO_PA, 0);
        gpio_hold_en(BSP_AUDIO_PA);

        gpio_hold_dis(BSP_LCD_BACKLIGHT);
        gpio_set_direction(BSP_LCD_BACKLIGHT, GPIO_MODE_OUTPUT);
        gpio_set_level(BSP_LCD_BACKLIGHT, 0);
        gpio_hold_en(BSP_LCD_BACKLIGHT);
    }

    /* For manual Tắt nguồn, keep CST816S alive in ~20 uA standby (RST held HIGH) so
     * either touching the screen (EXT1 GPIO4) or pressing BOOT (EXT0 GPIO0) wakes it.
     * For critical battery cutoff, hold touch RST LOW to eliminate all touch leakage. */
    gpio_hold_dis(BSP_TOUCH_RST);
    gpio_set_direction(BSP_TOUCH_RST, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_TOUCH_RST, keep_touch_wake ? 1 : 0);
    gpio_hold_en(BSP_TOUCH_RST);

    gpio_hold_dis(BSP_BUTTON_BOOT);
    gpio_hold_dis(BSP_TOUCH_INT);
    rtc_gpio_deinit(BSP_BUTTON_BOOT);
    rtc_gpio_deinit(BSP_TOUCH_INT);
    gpio_set_direction(BSP_BUTTON_BOOT, GPIO_MODE_INPUT);
    gpio_set_pull_mode(BSP_BUTTON_BOOT, GPIO_PULLUP_ONLY);
    if (keep_touch_wake) {
        gpio_intr_disable(BSP_TOUCH_INT);
        gpio_set_direction(BSP_TOUCH_INT, GPIO_MODE_INPUT);
        gpio_set_pull_mode(BSP_TOUCH_INT, GPIO_PULLUP_ONLY);
        if (!silent_rearm) {
            wait_pins_released(true, 1800);
            ensure_touch_int_not_stuck_low();
        }
    } else if (!silent_rearm) {
        wait_pins_released(false, 1800);
    }

    /* Arm independent wake sources: BOOT (EXT0) + TOUCH_INT (EXT1, if enabled) + RTC timer. */
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    uint32_t armed = 0;

    rtc_gpio_init(BSP_BUTTON_BOOT);
    rtc_gpio_set_direction(BSP_BUTTON_BOOT, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(BSP_BUTTON_BOOT);
    rtc_gpio_pulldown_dis(BSP_BUTTON_BOOT);
    if (esp_sleep_enable_ext0_wakeup(BSP_BUTTON_BOOT, 0) == ESP_OK) {
        armed |= POWER_WAKE_BIT_EXT0_BOOT;
    } else {
        ESP_LOGE(TAG, "Failed to arm EXT0 BOOT wakeup!");
    }

    if (keep_touch_wake) {
        rtc_gpio_init(BSP_TOUCH_INT);
        rtc_gpio_set_direction(BSP_TOUCH_INT, RTC_GPIO_MODE_INPUT_ONLY);
        rtc_gpio_pullup_en(BSP_TOUCH_INT);
        rtc_gpio_pulldown_dis(BSP_TOUCH_INT);
        if (esp_sleep_enable_ext1_wakeup_io(1ULL << BSP_TOUCH_INT, ESP_EXT1_WAKEUP_ANY_LOW) == ESP_OK) {
            armed |= POWER_WAKE_BIT_EXT1_TOUCH;
        } else {
            ESP_LOGE(TAG, "Failed to arm EXT1 TOUCH_INT wakeup!");
        }
    }

    if (timer_sec > 0) {
        if (esp_sleep_enable_timer_wakeup(timer_sec * 1000000ULL) == ESP_OK) {
            armed |= POWER_WAKE_BIT_TIMER;
        } else {
            ESP_LOGE(TAG, "Failed to arm Deep Sleep RTC timer wakeup!");
        }
    }

    if (!power_bc_is_valid(&s_rtc_bc)) {
        power_bc_init(&s_rtc_bc);
        s_rtc_bc.boot_count = 1;
    }
    s_rtc_bc.deep_sleep_reason = rtc_reason;
    s_rtc_bc.last_state = (uint32_t)bc_state;
    s_rtc_bc.wake_sources_armed = armed;
    if (!silent_rearm) {
        s_rtc_bc.sleep_seq++;
    }
    battery_state_t bat = {};
    app_state_get_battery(&bat);
    if (bat.valid && bat.present) {
        s_rtc_bc.last_bat_pct = bat.percent;
        s_rtc_bc.last_bat_mv = bat.voltage_mv;
    }
    power_bc_seal(&s_rtc_bc);

    ESP_LOGI(TAG, "esp_deep_sleep_start() now (reason=0x%08lx, armed=0x%02lx, touch=%d, timer=%llus)",
             (unsigned long)rtc_reason, (unsigned long)armed,
             keep_touch_wake ? 1 : 0, (unsigned long long)timer_sec);
    vTaskDelay(pdMS_TO_TICKS(30));
    esp_deep_sleep_start();
}

void enter_deep_sleep_poweroff(const char *reason, bool is_critical, int debug_deep_sec)
{
    s_in_sleep_cycle.store(true);
    apply_power_profile(true, false, POWER_WIFI_PS_NONE);
    wdt_feed_safe();

    ESP_LOGW(TAG, "Entering Deep Sleep (Tắt nguồn, reason=%s, critical=%d, debug_sec=%d)",
             reason ? reason : "-", is_critical ? 1 : 0, debug_deep_sec);

    power_state_t pwr = {};
    app_state_get_power(&pwr);
    pwr.mode = POWER_MODE_OFF;
    pwr.transition_kind = is_critical ? POWER_TRANSITION_CRITICAL_OFF : POWER_TRANSITION_POWEROFF;
    app_state_set_power(&pwr);
    app_state_set_mode(APP_MODE_POWER_TRANSITION);

    /* Flush NVS and notify backend while goodbye animation is visible. */
    app_state_flush_nvs();
    if (net_client_is_wifi_ready()) {
        net_client_post_power_event(is_critical ? "critical_poweroff" : "poweroff",
                                    "off", reason ? reason : "manual", 0, 0);
    }
    wdt_feed_safe();
    vTaskDelay(pdMS_TO_TICKS(debug_deep_sec > 0 ? 450 : 1200));
    wdt_feed_safe();

    audio_player_stop_sync();
    gpio_set_direction(BSP_AUDIO_PA, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_AUDIO_PA, 0);

    /* Do NOT hold bsp_display_lock() here: bsp_display_sleep(true) pauses LVGL,
     * puts ST77916 into DISPOFF+SLPIN, frees SPI2, and holds LCD pins cleanly. */
    if (bsp_display_sleep(true) != ESP_OK) {
        bsp_display_backlight_off();
    }

    net_client_suspend_for_sleep();
    wdt_feed_safe();

    uint32_t rtc_reason = kRtcReasonManualOff;
    power_bc_state_t bc_state = PM_BC_DS_MANUAL;
    bool keep_touch_wake = true;
    uint64_t timer_sec = kDeepManualCheckSec;

    if (debug_deep_sec > 0) {
        rtc_reason = kRtcReasonDebugDeep;
        bc_state = PM_BC_DS_DEBUG;
        keep_touch_wake = true;
        timer_sec = (uint64_t)debug_deep_sec;
    } else if (is_critical) {
        rtc_reason = kRtcReasonCriticalOff;
        bc_state = PM_BC_DS_CRIT;
        keep_touch_wake = false;
        timer_sec = kDeepCriticalCheckSec;
    }

    enter_deep_sleep_hw(rtc_reason, bc_state, keep_touch_wake, timer_sec, false);
}

void enter_light_sleep_loop(const char *reason, int debug_timer_sec, bool force_dim_first)
{
    s_in_sleep_cycle.store(true);
    apply_power_profile(true, false, POWER_WIFI_PS_NONE);
    wdt_feed_safe();

    if (force_dim_first) {
        ESP_LOGI(TAG, "Debug pre-dim step before Light Sleep");
        power_state_t dpwr = {};
        app_state_get_power(&dpwr);
        dpwr.mode = POWER_MODE_DIM;
        app_state_set_power(&dpwr);
        bsp_display_brightness_set(8);
        bc_update_state(PM_BC_DIM, 0, false, false);
        if (net_client_is_wifi_ready()) {
            net_client_post_power_event("dim", "dim", "debug_dim_before_sleep", 0, 0);
        }
        vTaskDelay(pdMS_TO_TICKS(350));
        wdt_feed_safe();
    }

    ESP_LOGI(TAG, "Entering Light Sleep (Ngủ, reason=%s, debug_timer=%ds)",
             reason ? reason : "-", debug_timer_sec);
    bc_update_state(PM_BC_LS_PREP, 0, false, true);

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
    wdt_feed_safe();
    vTaskDelay(pdMS_TO_TICKS(debug_timer_sec > 0 ? 450 : 1100));
    wdt_feed_safe();

    audio_player_stop_sync();
    gpio_set_direction(BSP_AUDIO_PA, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_AUDIO_PA, 0);
    gpio_hold_en(BSP_AUDIO_PA);

    /* Tear down LCD/QSPI/LVGL cleanly without holding bsp_display_lock(). */
    esp_err_t sleep_disp_err = bsp_display_sleep(true);
    if (sleep_disp_err != ESP_OK) {
        ESP_LOGE(TAG, "bsp_display_sleep(true) failed (%s) -> aborting Light Sleep safely",
                 esp_err_to_name(sleep_disp_err));
        gpio_hold_dis(BSP_AUDIO_PA);
        pwr.mode = POWER_MODE_AWAKE;
        pwr.transition_kind = POWER_TRANSITION_NONE;
        app_state_set_power(&pwr);
        app_state_set_mode(APP_MODE_IDLE);
        app_state_touch_activity();
        s_last_activity_us = esp_timer_get_time();
        battery_state_t bat_now = {};
        app_state_get_battery(&bat_now);
        bsp_display_wake_and_show(power_policy_is_on_battery(&bat_now) ? 22 : 88);
        bc_update_state(PM_BC_AWAKE, 0, true, false);
        s_req_kind.store(REQ_NONE);
        s_wake_guard_until_us.store(esp_timer_get_time() + kPostWakeGuardUs);
        s_in_sleep_cycle.store(false);
        return;
    }
    net_client_suspend_for_sleep();
    wdt_feed_safe();

    /* Ensure wake input pins are in clean digital GPIO input mode with pull-ups and
     * no stale RTC mux or holds, and CST816S is alive (BSP_TOUCH_RST held HIGH). */
    gpio_hold_dis(BSP_BUTTON_BOOT);
    gpio_hold_dis(BSP_TOUCH_INT);
    rtc_gpio_deinit(BSP_BUTTON_BOOT);
    rtc_gpio_deinit(BSP_TOUCH_INT);
    gpio_intr_disable(BSP_TOUCH_INT);
    gpio_set_direction(BSP_BUTTON_BOOT, GPIO_MODE_INPUT);
    gpio_set_pull_mode(BSP_BUTTON_BOOT, GPIO_PULLUP_ONLY);
    gpio_set_direction(BSP_TOUCH_INT, GPIO_MODE_INPUT);
    gpio_set_pull_mode(BSP_TOUCH_INT, GPIO_PULLUP_ONLY);

    wait_pins_released(true, 1500);
    ensure_touch_int_not_stuck_low();
    wdt_feed_safe();

    int64_t sleep_started_us = esp_timer_get_time();
    int measured_sleep_ma = 0;
    const char *wake_reason = "touch";
    bool escalate_critical = false;

    while (true) {
        esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
        uint32_t armed = 0;

        bool boot_ok = (gpio_wakeup_enable(BSP_BUTTON_BOOT, GPIO_INTR_LOW_LEVEL) == ESP_OK);
        bool touch_ok = (gpio_wakeup_enable(BSP_TOUCH_INT, GPIO_INTR_LOW_LEVEL) == ESP_OK);
        bool gpio_wk_ok = (esp_sleep_enable_gpio_wakeup() == ESP_OK);
        if (boot_ok && gpio_wk_ok) armed |= POWER_WAKE_BIT_BOOT_BTN;
        if (touch_ok && gpio_wk_ok) armed |= POWER_WAKE_BIT_TOUCH_INT;

        /* Fallback: if digital GPIO wakeup ever fails to arm, also arm RTC EXT0/EXT1. */
        if (!boot_ok || !touch_ok || !gpio_wk_ok) {
            ESP_LOGW(TAG, "Digital GPIO wake incomplete (boot=%d touch=%d en=%d) -> arming RTC fallback",
                     boot_ok ? 1 : 0, touch_ok ? 1 : 0, gpio_wk_ok ? 1 : 0);
            if (esp_sleep_enable_ext0_wakeup(BSP_BUTTON_BOOT, 0) == ESP_OK) {
                armed |= POWER_WAKE_BIT_EXT0_BOOT;
            }
            if (esp_sleep_enable_ext1_wakeup_io(1ULL << BSP_TOUCH_INT, ESP_EXT1_WAKEUP_ANY_LOW) == ESP_OK) {
                armed |= POWER_WAKE_BIT_EXT1_TOUCH;
            }
        }

        /* Always arm RTC timer safety wake (5 min normal, or debug_timer_sec in test). */
        uint64_t timer_us = (debug_timer_sec > 0)
                                ? (uint64_t)debug_timer_sec * 1000000ULL
                                : kLightSleepCheckSec * 1000000ULL;
        if (esp_sleep_enable_timer_wakeup(timer_us) == ESP_OK) {
            armed |= POWER_WAKE_BIT_TIMER;
        }

        bc_update_state(PM_BC_LS_SLEEP, armed, true, false);

#if CONFIG_ESP_TASK_WDT_EN
        esp_task_wdt_delete(nullptr);
#endif
        esp_err_t err = esp_light_sleep_start();
#if CONFIG_ESP_TASK_WDT_EN
        esp_task_wdt_add(nullptr);
        esp_task_wdt_reset();
#endif
        esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
        s_rtc_bc.last_wake_cause = (uint32_t)cause;
        power_bc_seal(&s_rtc_bc);

        if (err != ESP_OK) {
            ESP_LOGW(TAG, "esp_light_sleep_start returned %s", esp_err_to_name(err));
            wake_reason = "error";
            break;
        }

        /* Read BQ27220 right upon wake (before Wi-Fi/LCD turn on) to capture sleep current. */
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
            s_rtc_bc.timer_checks++;
            s_boot_diag.timer_checks = s_rtc_bc.timer_checks;
            power_bc_seal(&s_rtc_bc);
            if (debug_timer_sec > 0) {
                wake_reason = "debug_timer";
                break;
            }
            /* Silent periodic battery check passed; ensure touch isn't stuck and re-arm all wakes. */
            ensure_touch_int_not_stuck_low();
            continue;
        }

        if (cause == ESP_SLEEP_WAKEUP_EXT0 || gpio_get_level(BSP_BUTTON_BOOT) == 0) {
            wake_reason = "boot_btn";
        } else {
            wake_reason = "touch";
        }
        break;
    }

    int sleep_dur_sec = (int)((esp_timer_get_time() - sleep_started_us) / 1000000LL);
    gpio_wakeup_disable(BSP_BUTTON_BOOT);
    gpio_wakeup_disable(BSP_TOUCH_INT);
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    gpio_hold_dis(BSP_AUDIO_PA);
    gpio_set_direction(BSP_AUDIO_PA, GPIO_MODE_OUTPUT);
    gpio_set_level(BSP_AUDIO_PA, 0);
    wdt_feed_safe();

    if (escalate_critical) {
        enter_deep_sleep_poweroff("critical_in_sleep", true, 0);
        return;
    }

    bc_update_state(PM_BC_LS_WAKE, 0, false, false);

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
    int wake_bright = power_policy_is_on_battery(&bat_now) ? 22 : 88;
    esp_err_t wake_disp_err = bsp_display_wake_and_show(wake_bright);
    wdt_feed_safe();
    bsp_display_wake_diag_t diag = {};
    bsp_display_get_wake_diag(&diag);

    ESP_LOGI(TAG, "Woke from Light Sleep (%s) after %ds (sleep avg=%dmA, ws=0x%02lx, disp=%s, id_ok=%d, flush=%d, touch=%d)",
             wake_reason, sleep_dur_sec, measured_sleep_ma,
             (unsigned long)s_boot_diag.last_wake_mask,
             esp_err_to_name(wake_disp_err), (int)diag.panel_id_ok,
             (int)diag.flush_ok, (int)diag.touch_ok);

    /* Pack compact wake + display/touch self-test summary into backend reason. */
    snprintf(s_pending_wake_reason, sizeof(s_pending_wake_reason), "%s:d%d%d%d%d,t%d,w%02lx",
             wake_reason,
             diag.panel_id_ok ? 1 : 0,
             diag.panel_reinit_ok ? 1 : 0,
             diag.flush_ok ? 1 : 0,
             diag.backlight_ok ? 1 : 0,
             diag.touch_ok ? 1 : 0,
             (unsigned long)s_boot_diag.last_wake_mask);
    s_pending_sleep_dur_sec = sleep_dur_sec;
    s_pending_sleep_avg_ma = measured_sleep_ma;
    s_pending_wake_report = true;
    s_pending_wake_ota_check = true;
    if (s_pm_mutex) xSemaphoreTake(s_pm_mutex, portMAX_DELAY);
    s_wifi_ps_applied = -1;
    if (s_pm_mutex) xSemaphoreGive(s_pm_mutex);

    /* Drop any stale sleep request queued during transition/wake, and debounce for 1.5 s. */
    s_req_kind.store(REQ_NONE);
    int64_t woke_now = esp_timer_get_time();
    s_wake_guard_until_us.store(woke_now + kPostWakeGuardUs);
    /* Give freshly woken Wi-Fi 6 s of WIFI_PS_NONE so reconnect, wake report & immediate tap-to-talk are fast. */
    s_boost_until_us.store(woke_now + 6000000LL);
    bc_update_state(PM_BC_AWAKE, 0, false, false);
    s_in_sleep_cycle.store(false);
    net_client_resume_from_sleep();
}

void power_mgr_task(void *)
{
#if CONFIG_ESP_TASK_WDT_EN
    esp_task_wdt_add(nullptr);
#endif
    s_last_activity_us = esp_timer_get_time();
    if (s_woke_from_deep_sleep) {
        snprintf(s_pending_wake_reason, sizeof(s_pending_wake_reason), "deep_%s",
                 s_boot_diag.wake_cause[0] ? s_boot_diag.wake_cause : "boot");
        s_pending_sleep_dur_sec = 0;
        s_pending_sleep_avg_ma = 0;
        s_pending_wake_report = true;
        s_pending_wake_ota_check = true;
    }

    int crit_consecutive = 0;
    power_mode_t last_reported_pm = POWER_MODE_AWAKE;
    bool prev_on_battery = false;
    int64_t thinking_since_us = 0;

    while (true) {
        wdt_feed_safe();

        /* 1. Deliver pending boot/wake reports as soon as Wi-Fi connects (before any new sleep!). */
        if (s_pending_boot_report && net_client_is_wifi_ready()) {
            if (net_client_post_power_event("boot", "awake", s_boot_diag.boot_summary, 0, 0)) {
                s_pending_boot_report = false;
                ESP_LOGI(TAG, "Reported boot event to backend: %s", s_boot_diag.boot_summary);
            }
            wdt_feed_safe();
        }
        if (s_pending_wake_report && net_client_is_wifi_ready()) {
            if (net_client_post_power_event("wake", "awake", s_pending_wake_reason,
                                            s_pending_sleep_dur_sec, s_pending_sleep_avg_ma)) {
                s_pending_wake_report = false;
            }
            wdt_feed_safe();
        }
        if (s_pending_wake_ota_check && !s_pending_boot_report && !s_pending_wake_report &&
            net_client_is_wifi_ready()) {
            s_pending_wake_ota_check = false;
            ota_updater_check_silent();
        }

        /* 2. Handle explicit manual Sleep / Power Off / Debug Sleep-Test requests. */
        int req = s_req_kind.exchange(REQ_NONE);
        if (req == REQ_SLEEP) {
            enter_light_sleep_loop(s_req_reason[0] ? s_req_reason : "manual", 0, false);
            continue;
        }
        if (req == REQ_SLEEP_TEST) {
            int sec = s_req_test_sec.load();
            if (sec < 5) sec = 5;
            if (sec > 60) sec = 60;
            bool force_dim = s_req_test_force_dim.exchange(false);
            enter_light_sleep_loop(force_dim ? "debug_dim_test" : "debug_test", sec, force_dim);
            continue;
        }
        if (req == REQ_DEEP_TEST) {
            int sec = s_req_test_sec.load();
            if (sec < 5) sec = 5;
            if (sec > 60) sec = 60;
            enter_deep_sleep_poweroff("debug_deep_test", false, sec);
            continue;
        }
        if (req == REQ_POWEROFF || req == REQ_CRITICAL_OFF) {
            enter_deep_sleep_poweroff(s_req_reason[0] ? s_req_reason : "manual",
                                      req == REQ_CRITICAL_OFF, 0);
            continue;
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

            /* Safety watchdog: never allow the thinking screen ('Đợi Thỏ xíu...') to hang >20 s. */
            if (snap->mode == APP_MODE_THINKING) {
                if (thinking_since_us == 0) thinking_since_us = now_us;
                if (now_us - thinking_since_us >= 20000000LL) {
                    ESP_LOGW(TAG, "THINKING screen watchdog (>20s) -> returning to IDLE");
                    thinking_since_us = 0;
                    app_state_set_notice("Thỏ chưa nghe rõ, thử lại nhé!", 3500);
                    app_state_set_mode(APP_MODE_IDLE);
                    snap->mode = APP_MODE_IDLE;
                    act.mode = APP_MODE_IDLE;
                }
            } else {
                thinking_since_us = 0;
            }

            /* Reset inactivity timer when transitioning from USB -> battery so unplugging
             * after sitting idle on USB does not immediately put the device to sleep. */
            bool now_on_battery = power_policy_is_on_battery(&snap->battery);
            if (!prev_on_battery && now_on_battery) {
                s_last_activity_us = now_us;
                ESP_LOGI(TAG, "Switched USB -> battery: inactivity clock reset");
            }
            prev_on_battery = now_on_battery;

            /* Any touch or busy state resets the battery inactivity clock. */
            if (snap->last_touch_us > s_last_activity_us) {
                s_last_activity_us = snap->last_touch_us;
            }
            if (sleep_policy_is_busy(&act) || s_active_hold_count.load() > 0) {
                s_last_activity_us = now_us;
            }

            power_policy_eval_t ev = power_policy_eval(
                &snap->battery, &act, now_us, s_last_activity_us,
                snap->cfg.battery_dim_minutes, snap->cfg.battery_sleep_minutes);

            apply_power_profile(ev.want_high_perf, ev.want_auto_light_sleep, ev.want_wifi_ps);

            power_state_t pwr = snap->power;
            pwr.mode = ev.power_mode;
            pwr.on_battery = ev.on_battery;
            pwr.low_fps_idle = ev.want_low_fps;
            pwr.wifi_modem_sleep = (s_wifi_ps_applied != POWER_WIFI_PS_NONE);
            pwr.wifi_ps_level = s_wifi_ps_applied >= 0 ? s_wifi_ps_applied : (int)ev.want_wifi_ps;
            app_state_set_power(&pwr);

            if (ev.power_mode == POWER_MODE_DIM && last_reported_pm != POWER_MODE_DIM) {
                ESP_LOGI(TAG, "Battery inactivity dim active (%d min idle)",
                         snap->cfg.battery_dim_minutes);
                bc_update_state(PM_BC_DIM, 0, false, false);
                if (net_client_is_wifi_ready()) {
                    net_client_post_power_event("dim", "dim", "inactivity", 0, 0);
                }
            } else if (ev.power_mode == POWER_MODE_AWAKE && last_reported_pm != POWER_MODE_AWAKE) {
                bc_update_state(PM_BC_AWAKE, 0, false, false);
            }
            last_reported_pm = ev.power_mode;

            bool want_crit_off = ev.should_critical_off;
            bool want_auto_sleep = ev.should_auto_sleep;
            int bat_pct = snap->battery.percent;
            int bat_mv = snap->battery.voltage_mv;
            heap_caps_free(snap);

            /* Require 2 consecutive ticks of critical reading to avoid transient spikes. */
            if (want_crit_off) {
                crit_consecutive++;
                if (crit_consecutive >= 2) {
                    ESP_LOGW(TAG, "Critical battery protection triggered (%d%%, %dmV)",
                             bat_pct, bat_mv);
                    enter_deep_sleep_poweroff("critical_battery", true, 0);
                    continue;
                }
            } else {
                crit_consecutive = 0;
            }

            if (want_auto_sleep) {
                enter_light_sleep_loop("inactivity", 0, false);
                continue;
            }
        }

        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(2000));
    }
}

} // namespace

void power_mgr_early_boot_init(void)
{
    esp_reset_reason_t rst = esp_reset_reason();
    esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    uint64_t ext1_status = (cause == ESP_SLEEP_WAKEUP_EXT1) ? esp_sleep_get_ext1_wakeup_status() : 0;

    bool prev_valid = power_bc_is_valid(&s_rtc_bc);
    power_rtc_breadcrumb_t prev = {};
    if (prev_valid) {
        prev = s_rtc_bc;
    }

    /* Silent periodic RTC timer wake from Deep Sleep (runs BEFORE display/audio init -> zero flash). */
    if (cause == ESP_SLEEP_WAKEUP_TIMER && prev_valid &&
        (prev.deep_sleep_reason == kRtcReasonManualOff ||
         prev.deep_sleep_reason == kRtcReasonCriticalOff)) {
        device_config_t cfg_boot = {};
        app_state_get_config(&cfg_boot);
        if (cfg_boot.battery_capacity_mah >= BSP_BATTERY_MIN_CAPACITY_MAH &&
            cfg_boot.battery_capacity_mah <= BSP_BATTERY_MAX_CAPACITY_MAH) {
            bsp_battery_set_design_capacity((uint16_t)cfg_boot.battery_capacity_mah);
        }
        bool bat_ok = false;
        battery_state_t bat = {};
        if (bsp_battery_init() == ESP_OK) {
            bat_ok = read_quick_battery(&bat);
            if (bat_ok) app_state_set_battery(&bat);
        }

        if (prev.deep_sleep_reason == kRtcReasonCriticalOff) {
            if (bat_ok && !power_policy_should_refuse_wake(&bat)) {
                ESP_LOGI(TAG, "Silent critical timer wake: battery/USB recovered (%d%%, %dmV, usb=%d) -> full boot",
                         bat.percent, bat.voltage_mv, bat.usb_present ? 1 : 0);
            } else {
                s_rtc_bc.timer_checks++;
                ESP_LOGI(TAG, "Silent critical timer wake #%lu: still critical -> back to deep sleep",
                         (unsigned long)s_rtc_bc.timer_checks);
                enter_deep_sleep_hw(kRtcReasonCriticalOff, PM_BC_DS_TIMER_REARM, false,
                                    kDeepCriticalCheckSec, true);
            }
        } else {
            /* Manual Tắt nguồn periodic safety check: escalate if critical, else re-arm all wake sources. */
            s_rtc_bc.timer_checks++;
            if (bat_ok && power_policy_is_critical_cutoff(&bat)) {
                ESP_LOGW(TAG, "Silent manual-off timer wake #%lu: battery critical (%d%%, %dmV) -> critical cutoff",
                         (unsigned long)s_rtc_bc.timer_checks, bat.percent, bat.voltage_mv);
                enter_deep_sleep_hw(kRtcReasonCriticalOff, PM_BC_DS_CRIT, false,
                                    kDeepCriticalCheckSec, true);
            } else {
                ESP_LOGI(TAG, "Silent manual-off timer wake #%lu: OK (%d%%, %dmV) -> refreshing deep sleep wakes",
                         (unsigned long)s_rtc_bc.timer_checks,
                         bat_ok ? bat.percent : -1, bat_ok ? bat.voltage_mv : 0);
                enter_deep_sleep_hw(kRtcReasonManualOff, PM_BC_DS_TIMER_REARM, true,
                                    kDeepManualCheckSec, true);
            }
        }
    }

    /* Normal full boot: record diagnostics & update RTC breadcrumb. */
    memset(&s_boot_diag, 0, sizeof(s_boot_diag));
    utf8_copy(s_boot_diag.reset_reason, sizeof(s_boot_diag.reset_reason), reset_reason_name(rst));
    utf8_copy(s_boot_diag.wake_cause, sizeof(s_boot_diag.wake_cause), wake_cause_name(cause));
    s_boot_diag.rtc_bc_valid = prev_valid;
    utf8_copy(s_boot_diag.prev_state, sizeof(s_boot_diag.prev_state),
              prev_valid ? power_bc_state_name(prev.last_state) : "cold");
    s_boot_diag.prev_wake_mask = prev_valid ? prev.wake_sources_armed : 0;

    if (!prev_valid) {
        power_bc_init(&s_rtc_bc);
    }
    s_rtc_bc.boot_count++;
    s_rtc_bc.last_state = (uint32_t)PM_BC_BOOT;
    s_rtc_bc.last_wake_cause = (uint32_t)cause;

    s_woke_from_deep_sleep = (cause != ESP_SLEEP_WAKEUP_UNDEFINED);
    s_critical_lockout_pending = (prev_valid && prev.deep_sleep_reason == kRtcReasonCriticalOff &&
                                  cause != ESP_SLEEP_WAKEUP_UNDEFINED);
    if (!s_critical_lockout_pending) {
        s_rtc_bc.deep_sleep_reason = kRtcReasonNone;
    }
    power_bc_seal(&s_rtc_bc);

    s_boot_diag.boot_count = s_rtc_bc.boot_count;
    s_boot_diag.sleep_seq = s_rtc_bc.sleep_seq;
    s_boot_diag.timer_checks = s_rtc_bc.timer_checks;
    s_boot_diag.last_wake_mask = s_boot_diag.prev_wake_mask;

    if (cause == ESP_SLEEP_WAKEUP_EXT1 && ext1_status != 0) {
        snprintf(s_boot_diag.boot_summary, sizeof(s_boot_diag.boot_summary),
                 "rst=%s wc=%s(0x%llx) prev=%s ws=0x%02lx b=%lu seq=%lu tc=%lu",
                 s_boot_diag.reset_reason, s_boot_diag.wake_cause,
                 (unsigned long long)ext1_status, s_boot_diag.prev_state,
                 (unsigned long)s_boot_diag.prev_wake_mask,
                 (unsigned long)s_boot_diag.boot_count,
                 (unsigned long)s_boot_diag.sleep_seq,
                 (unsigned long)s_boot_diag.timer_checks);
    } else {
        snprintf(s_boot_diag.boot_summary, sizeof(s_boot_diag.boot_summary),
                 "rst=%s wc=%s prev=%s ws=0x%02lx b=%lu seq=%lu tc=%lu",
                 s_boot_diag.reset_reason, s_boot_diag.wake_cause,
                 s_boot_diag.prev_state,
                 (unsigned long)s_boot_diag.prev_wake_mask,
                 (unsigned long)s_boot_diag.boot_count,
                 (unsigned long)s_boot_diag.sleep_seq,
                 (unsigned long)s_boot_diag.timer_checks);
    }

    s_pending_boot_report = true;
    ESP_LOGI(TAG, "Boot diag: %s (rtc_valid=%d)", s_boot_diag.boot_summary, prev_valid ? 1 : 0);
}

void power_mgr_release_sleep_holds(void)
{
    /* Release all RTC GPIO holds that may persist across deep sleep before any
     * audio, LCD, or touch driver configures these pins. */
    gpio_hold_dis(BSP_AUDIO_PA);
    gpio_hold_dis(BSP_LCD_BACKLIGHT);
    gpio_hold_dis(BSP_LCD_RST);
    gpio_hold_dis(BSP_LCD_CS);
    gpio_hold_dis(BSP_TOUCH_RST);
    gpio_hold_dis(BSP_BUTTON_BOOT);
    gpio_hold_dis(BSP_TOUCH_INT);
    rtc_gpio_deinit(BSP_BUTTON_BOOT);
    rtc_gpio_deinit(BSP_TOUCH_INT);
}

void power_mgr_early_boot_guard(void)
{
    if (!s_critical_lockout_pending) {
        return;
    }

    /* Critical-battery wake lockout: refuse full boot unless charging or above threshold. */
    device_config_t cfg_boot = {};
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
            enter_deep_sleep_hw(kRtcReasonCriticalOff, PM_BC_DS_CRIT, false,
                                kDeepCriticalCheckSec, false);
        }
    }
    s_critical_lockout_pending = false;
    s_rtc_bc.deep_sleep_reason = kRtcReasonNone;
    power_bc_seal(&s_rtc_bc);
}

void power_mgr_start(void)
{
    if (!s_pm_mutex) {
        s_pm_mutex = xSemaphoreCreateMutex();
    }
#if CONFIG_PM_ENABLE
    esp_pm_config_t pm_cfg = {};
    pm_cfg.max_freq_mhz = 240;
    pm_cfg.min_freq_mhz = 80; /* Keep APB/Octal PSRAM stable at 80 MHz while active; auto light sleep handles idle */
#if CONFIG_FREERTOS_USE_TICKLESS_IDLE
    pm_cfg.light_sleep_enable = true;
#else
    pm_cfg.light_sleep_enable = false;
#endif
    esp_err_t pm_err = esp_pm_configure(&pm_cfg);
    if (pm_err == ESP_OK) {
        s_auto_ls_configured = pm_cfg.light_sleep_enable;
        esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "sp_high_perf", &s_cpu_max_lock);
        esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "sp_no_ls", &s_no_ls_lock);
        if (s_cpu_max_lock) {
            esp_pm_lock_acquire(s_cpu_max_lock);
            s_cpu_max_held = true;
        }
        if (s_no_ls_lock) {
            esp_pm_lock_acquire(s_no_ls_lock);
            s_no_ls_held = true;
        }
        ESP_LOGI(TAG, "CPU DFS configured: %d..%d MHz (auto_light_sleep=%s)",
                 pm_cfg.min_freq_mhz, pm_cfg.max_freq_mhz,
                 pm_cfg.light_sleep_enable ? "ENABLED" : "DISABLED");
    } else {
        ESP_LOGW(TAG, "esp_pm_configure failed: %s", esp_err_to_name(pm_err));
    }
#endif
    bc_update_state(PM_BC_AWAKE, 0, false, false);
    xTaskCreatePinnedToCore(power_mgr_task, "power_mgr", 6144, nullptr, 3, &s_power_task, 1);
}

void power_mgr_mark_ota_reboot(void)
{
    bc_update_state(PM_BC_OTA_REBOOT, 0, false, false);
}

bool power_mgr_request_sleep(const char *reason)
{
    if (s_in_sleep_cycle.load() || app_state_get_mode() == APP_MODE_POWER_TRANSITION) {
        ESP_LOGW(TAG, "Ignoring duplicate sleep request (%s): already in sleep transition",
                 reason ? reason : "manual");
        return false;
    }
    if (esp_timer_get_time() < s_wake_guard_until_us.load()) {
        ESP_LOGW(TAG, "Ignoring sleep request (%s): inside post-wake debounce window",
                 reason ? reason : "manual");
        return false;
    }
    int expected = REQ_NONE;
    if (!s_req_kind.compare_exchange_strong(expected, REQ_SLEEP)) {
        ESP_LOGW(TAG, "Ignoring sleep request (%s): request %d already pending",
                 reason ? reason : "manual", expected);
        return false;
    }
    utf8_copy(s_req_reason, sizeof(s_req_reason), reason ? reason : "manual");
    if (s_power_task) xTaskNotifyGive(s_power_task);
    return true;
}

bool power_mgr_request_sleep_test_ex(int wake_sec, bool deep_mode, bool force_dim,
                                     bool *second_rejected_out)
{
    if (second_rejected_out) *second_rejected_out = false;
    app_mode_t m = app_state_get_mode();
    if (s_in_sleep_cycle.load() ||
        m == APP_MODE_PLAYING || m == APP_MODE_LISTENING || m == APP_MODE_THINKING ||
        m == APP_MODE_OTA || m == APP_MODE_POWER_TRANSITION || audio_player_is_active()) {
        return false;
    }
    if (wake_sec < 5) wake_sec = 5;
    if (wake_sec > 60) wake_sec = 60;

    int target_req = deep_mode ? REQ_DEEP_TEST : REQ_SLEEP_TEST;
    int expected = REQ_NONE;
    if (!s_req_kind.compare_exchange_strong(expected, target_req)) {
        return false;
    }
    s_req_test_sec.store(wake_sec);
    s_req_test_force_dim.store(!deep_mode && force_dim);
    utf8_copy(s_req_reason, sizeof(s_req_reason), deep_mode ? "debug_deep_test" : "debug_test");

    if (second_rejected_out) {
        /* Immediately attempt a duplicate request to verify re-entrancy rejection! */
        bool second_ok = deep_mode
                             ? power_mgr_request_poweroff("double_test", false)
                             : power_mgr_request_sleep("double_test");
        *second_rejected_out = !second_ok;
    }

    if (s_power_task) xTaskNotifyGive(s_power_task);
    return true;
}

bool power_mgr_request_sleep_test(int wake_sec)
{
    return power_mgr_request_sleep_test_ex(wake_sec, false, false, nullptr);
}

bool power_mgr_request_poweroff(const char *reason, bool is_critical)
{
    if (!is_critical && (s_in_sleep_cycle.load() || app_state_get_mode() == APP_MODE_POWER_TRANSITION)) {
        ESP_LOGW(TAG, "Ignoring duplicate poweroff request (%s): already in transition",
                 reason ? reason : "manual");
        return false;
    }
    int target = is_critical ? REQ_CRITICAL_OFF : REQ_POWEROFF;
    if (!is_critical) {
        int expected = REQ_NONE;
        if (!s_req_kind.compare_exchange_strong(expected, target)) {
            ESP_LOGW(TAG, "Ignoring poweroff request (%s): request %d already pending",
                     reason ? reason : "manual", expected);
            return false;
        }
    } else {
        s_req_kind.store(target);
    }
    utf8_copy(s_req_reason, sizeof(s_req_reason), reason ? reason : "manual");
    if (s_power_task) xTaskNotifyGive(s_power_task);
    return true;
}

void power_mgr_get_boot_diag(power_boot_diag_t *out)
{
    if (!out) return;
    *out = s_boot_diag;
    out->in_sleep_cycle = s_in_sleep_cycle.load();
}

void power_mgr_boost_now(void)
{
    int64_t now_us = esp_timer_get_time();
    s_last_activity_us = now_us;
    s_boost_until_us.store(now_us + 5000000LL); /* Hold HIGH_PERF + WIFI_PS_NONE >= 5 s */
    apply_power_profile(true, false, POWER_WIFI_PS_NONE);
    if (s_power_task) xTaskNotifyGive(s_power_task);
}

void power_mgr_acquire_active(void)
{
    s_active_hold_count.fetch_add(1);
    int64_t now_us = esp_timer_get_time();
    s_last_activity_us = now_us;
    apply_power_profile(true, false, POWER_WIFI_PS_NONE);
}

void power_mgr_release_active(void)
{
    int prev = s_active_hold_count.fetch_sub(1);
    if (prev <= 1) {
        if (prev < 1) s_active_hold_count.store(0);
        if (s_power_task) xTaskNotifyGive(s_power_task);
    }
}

size_t power_mgr_format_pm_report(char *buf, size_t cap)
{
    if (!buf || cap < 32) return 0;
    buf[0] = '\0';
#if CONFIG_PM_ENABLE
    esp_pm_config_t cfg = {};
    esp_pm_get_configuration(&cfg);
    int n = snprintf(buf, cap,
                     "pm: min=%d max=%d auto_ls=%d high_perf_held=%d no_ls_held=%d active_holds=%d wifi_ps=%s\n"
                     "boot: %s\n",
                     cfg.min_freq_mhz, cfg.max_freq_mhz,
                     cfg.light_sleep_enable ? 1 : 0,
                     s_cpu_max_held ? 1 : 0,
                     s_no_ls_held ? 1 : 0,
                     s_active_hold_count.load(),
                     wifi_ps_name(s_wifi_ps_applied),
                     s_boot_diag.boot_summary);
    if (n < 0) n = 0;
    size_t pos = (size_t)n < cap ? (size_t)n : cap - 1;
#if CONFIG_PM_PROFILING
    if (pos + 16 < cap) {
        FILE *f = fmemopen(buf + pos, cap - pos - 1, "w");
        if (f) {
            esp_pm_dump_locks(f);
            fprintf(f, "\nActive esp_timers:\n");
            esp_timer_dump(f);
            long wrote = ftell(f);
            fclose(f);
            if (wrote > 0) {
                pos += (size_t)wrote;
                if (pos >= cap) pos = cap - 1;
                buf[pos] = '\0';
            }
        }
    }
#endif
    return pos;
#else
    return (size_t)snprintf(buf, cap, "pm: disabled\nboot: %s\n", s_boot_diag.boot_summary);
#endif
}
