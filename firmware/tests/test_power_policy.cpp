/* SPDX-License-Identifier: Apache-2.0
 * Host unit tests for firmware/main/power_policy.h. */
#include <cstdio>
#include <string>
#include "power_policy.h"

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                                  \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));        \
            g_failures++;                                                                 \
        }                                                                                 \
    } while (0)

battery_state_t make_bat(bool present, bool usb, int pct, int mv)
{
    battery_state_t b = {};
    b.valid = true;
    b.gauge_ok = true;
    b.present = present;
    b.usb_present = usb;
    b.charging = usb && present && pct < 100;
    b.charge_done = usb && present && pct >= 100;
    b.percent = pct;
    b.voltage_mv = mv;
    return b;
}

sleep_activity_t make_act(app_mode_t mode, bool audio = false, bool task = false, bool pending = false)
{
    sleep_activity_t a = {};
    a.mode = mode;
    a.audio_active = audio;
    a.active_task = task;
    a.pending_task = pending;
    return a;
}

void test_usb_keeps_full_performance_and_never_auto_sleeps()
{
    auto bat = make_bat(true, true, 80, 4050);
    auto act = make_act(APP_MODE_IDLE);
    auto ev = power_policy_eval(&bat, &act, 3600LL * 1000000LL, 0, 1, 3);
    CHECK(!ev.on_battery, "charging on USB is not on_battery");
    CHECK(ev.want_high_perf, "USB keeps high perf");
    CHECK(!ev.want_modem_sleep && ev.want_wifi_ps == POWER_WIFI_PS_NONE, "USB keeps WIFI_PS_NONE");
    CHECK(!ev.want_auto_light_sleep, "USB disables auto light sleep");
    CHECK(!ev.dim_active && !ev.should_auto_sleep, "USB never triggers battery dim/auto-sleep");
}

void test_battery_inactivity_dim_and_auto_sleep()
{
    auto bat = make_bat(true, false, 65, 3860);
    auto act = make_act(APP_MODE_IDLE);
    int64_t t0 = 100LL * 1000000LL;

    /* 30s idle: MAX_MODEM + auto light sleep + low fps, not dimmed yet */
    auto e1 = power_policy_eval(&bat, &act, t0 + 30LL * 1000000LL, t0, 1, 3);
    CHECK(e1.on_battery && e1.want_modem_sleep && e1.want_wifi_ps == POWER_WIFI_PS_MAX,
          "30s battery idle enables WIFI_PS_MAX_MODEM");
    CHECK(e1.want_auto_light_sleep && e1.want_low_fps,
          "30s battery idle enables auto light sleep + low fps");
    CHECK(!e1.dim_active && !e1.should_auto_sleep, "30s should not dim or sleep");

    /* 1 min idle: dimmed, not sleeping yet */
    auto e2 = power_policy_eval(&bat, &act, t0 + 60LL * 1000000LL, t0, 1, 3);
    CHECK(e2.dim_active && e2.power_mode == POWER_MODE_DIM, "1 min idle should dim");
    CHECK(!e2.should_auto_sleep, "1 min should not sleep yet (needs 3 min)");

    /* 3 min idle: auto-sleep triggers */
    auto e3 = power_policy_eval(&bat, &act, t0 + 180LL * 1000000LL, t0, 1, 3);
    CHECK(e3.should_auto_sleep, "3 min idle should auto-sleep");
}

void test_story_and_tasks_block_battery_dim_and_sleep()
{
    auto bat = make_bat(true, false, 60, 3840);
    int64_t t0 = 10LL * 1000000LL;
    int64_t t_late = t0 + 3600LL * 1000000LL;

    /* Story playing: high perf + WIFI_PS_NONE (no auto light sleep during streaming) */
    auto a_play = make_act(APP_MODE_PLAYING, true);
    auto ep = power_policy_eval(&bat, &a_play, t_late, t0, 1, 3);
    CHECK(ep.want_high_perf && !ep.want_auto_light_sleep, "story playback keeps high perf / no auto-ls");
    CHECK(ep.want_wifi_ps == POWER_WIFI_PS_NONE, "story playback holds WIFI_PS_NONE");
    CHECK(!ep.dim_active && !ep.should_auto_sleep, "story never triggers battery auto-sleep");

    /* Voice listening: high perf + WIFI_PS_NONE */
    auto a_listen = make_act(APP_MODE_LISTENING, false);
    auto el = power_policy_eval(&bat, &a_listen, t_late, t0, 1, 3);
    CHECK(el.want_high_perf && el.want_wifi_ps == POWER_WIFI_PS_NONE, "voice listening forces WIFI_PS_NONE");

    /* Active mission task */
    auto a_task = make_act(APP_MODE_TASK_ACTIVE, false, true, false);
    auto et = power_policy_eval(&bat, &a_task, t_late, t0, 1, 3);
    CHECK(!et.dim_active && !et.should_auto_sleep, "active task never triggers battery auto-sleep");
    CHECK(et.want_wifi_ps == POWER_WIFI_PS_MIN, "active task uses WIFI_PS_MIN_MODEM");

    /* Pending parent approval */
    auto a_pend = make_act(APP_MODE_IDLE, false, false, true);
    auto epend = power_policy_eval(&bat, &a_pend, t_late, t0, 1, 3);
    CHECK(!epend.dim_active && !epend.should_auto_sleep, "pending approval never triggers battery auto-sleep");
}

void test_critical_cutoff_and_wake_lockout()
{
    auto bat_low_pct = make_bat(true, false, 4, 3490);
    CHECK(power_policy_is_critical_cutoff(&bat_low_pct), "<5% triggers critical cutoff");
    CHECK(power_policy_should_refuse_wake(&bat_low_pct), "4% refuses full wake");

    auto bat_low_mv = make_bat(true, false, 7, 3380);
    CHECK(power_policy_is_critical_cutoff(&bat_low_mv), "<3.4V triggers critical cutoff");
    CHECK(power_policy_should_refuse_wake(&bat_low_mv), "3.38V refuses full wake");

    /* Plugging USB charger allows waking immediately even at 4% */
    auto bat_usb = make_bat(true, true, 4, 3650);
    CHECK(!power_policy_is_critical_cutoff(&bat_usb), "charging on USB never cuts off");
    CHECK(!power_policy_should_refuse_wake(&bat_usb), "charging on USB allows full wake");

    /* Above recovery threshold allows wake */
    auto bat_ok = make_bat(true, false, 10, 3620);
    CHECK(!power_policy_should_refuse_wake(&bat_ok), "10% / 3.62V allows full wake");
}

void test_rtc_breadcrumb_crc_and_states()
{
    power_rtc_breadcrumb_t bc = {};
    CHECK(!power_bc_is_valid(&bc), "zeroed RTC memory must fail CRC check");

    power_bc_init(&bc);
    CHECK(power_bc_is_valid(&bc), "initialized breadcrumb must pass CRC");
    CHECK(bc.boot_count == 0 && bc.last_state == PM_BC_NONE, "initial values clean");

    bc.boot_count = 3;
    bc.last_state = PM_BC_DS_MANUAL;
    bc.wake_sources_armed = POWER_WAKE_BIT_EXT0_BOOT | POWER_WAKE_BIT_EXT1_TOUCH | POWER_WAKE_BIT_TIMER;
    bc.sleep_seq = 5;
    bc.timer_checks = 2;
    power_bc_seal(&bc);
    CHECK(power_bc_is_valid(&bc), "sealed breadcrumb must pass CRC");
    CHECK(std::string(power_bc_state_name(bc.last_state)) == "ds_man", "state name matches");

    /* Single-bit corruption in RTC RAM must invalidate breadcrumb */
    bc.sleep_seq ^= 1u;
    CHECK(!power_bc_is_valid(&bc), "corrupted breadcrumb must fail CRC");
}

} // namespace

int main()
{
    test_usb_keeps_full_performance_and_never_auto_sleeps();
    test_battery_inactivity_dim_and_auto_sleep();
    test_story_and_tasks_block_battery_dim_and_sleep();
    test_critical_cutoff_and_wake_lockout();
    test_rtc_breadcrumb_crc_and_states();
    if (g_failures == 0) {
        std::printf("ALL POWER POLICY TESTS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "%d FAILURE(S)\n", g_failures);
    return 1;
}
