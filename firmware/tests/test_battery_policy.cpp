/* SPDX-License-Identifier: Apache-2.0
 * Host unit tests for firmware/main/battery_policy.h. */
#include <cstdio>
#include <cstdlib>
#include "battery_policy.h"

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                                  \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));        \
            g_failures++;                                                                 \
        }                                                                                 \
    } while (0)

battery_raw_sample_t make_sample(int pct, int mv, int avg_ma, uint16_t status, int64_t sec)
{
    battery_raw_sample_t s = {};
    s.gauge_ok = true;
    s.present = true;
    s.initialized = true;
    s.raw_percent = pct;
    s.voltage_mv = mv;
    s.current_ma = avg_ma;
    s.average_current_ma = avg_ma;
    s.battery_status = status;
    s.time_to_empty_min = avg_ma < 0 ? 120 : -1;
    s.time_to_full_min = avg_ma > 0 ? 45 : -1;
    s.temperature_c = 29.5f;
    s.now_us = sec * 1000000LL;
    return s;
}

void test_no_battery_usb_only()
{
    battery_policy_ctx_t ctx;
    battery_policy_init(&ctx);

    battery_raw_sample_t s = {};
    s.gauge_ok = false;
    s.present = false;
    s.now_us = 1000000LL;
    battery_policy_ingest(&ctx, &s);

    CHECK(ctx.state.valid, "usb-only state should be valid");
    CHECK(!ctx.state.present, "usb-only present must be false");
    CHECK(ctx.state.usb_present, "usb-only usb_present must be true");
    CHECK(ctx.state.level == BATTERY_LEVEL_NO_BATTERY, "level must be NO_BATTERY");
    CHECK(ctx.state.percent == -1, "percent must be -1 when absent");

    auto act = battery_policy_eval_actions(&ctx, APP_MODE_IDLE, false);
    CHECK(!act.should_speak_low && !act.block_new_stories && !act.block_ota,
          "no warnings or blocks in USB-only mode");
}

void test_smoothing_eliminates_1pct_jitter()
{
    battery_policy_ctx_t ctx;
    battery_policy_init(&ctx);

    auto s1 = make_sample(75, 3920, -180, 0x0009, 10);
    battery_policy_ingest(&ctx, &s1);
    CHECK(ctx.state.percent == 75, "initial seed should equal raw 75%");
    CHECK(ctx.state.level == BATTERY_LEVEL_NORMAL, "75% discharging is normal");

    /* Single-poll dip to 74% should not immediately flip displayed % */
    auto s2 = make_sample(74, 3915, -180, 0x0009, 25);
    battery_policy_ingest(&ctx, &s2);
    CHECK(ctx.state.percent == 75, "single 1% jitter should hold at 75%");

    /* Bounce back to 75% resets pending step */
    auto s3 = make_sample(75, 3920, -180, 0x0009, 40);
    battery_policy_ingest(&ctx, &s3);
    CHECK(ctx.state.percent == 75, "bounce back holds 75%");

    /* Sustained 74% over consecutive polls transitions smoothly to 74% */
    for (int i = 0; i < 4; i++) {
        auto sd = make_sample(74, 3910, -180, 0x0009, 55 + i * 15);
        battery_policy_ingest(&ctx, &sd);
    }
    CHECK(ctx.state.percent == 74, "sustained 74% should settle to 74%");
}

void test_charging_and_full_detection()
{
    battery_policy_ctx_t ctx;
    battery_policy_init(&ctx);

    /* Actively charging at 60%, +280 mA, DSG=0 */
    auto sc = make_sample(60, 4010, 280, 0x0008, 10);
    battery_policy_ingest(&ctx, &sc);
    CHECK(ctx.state.charging && ctx.state.usb_present && !ctx.state.charge_done,
          "positive current should classify as charging");
    CHECK(ctx.state.level == BATTERY_LEVEL_CHARGING, "level should be CHARGING");

    /* Full charge done: 100%, FC=1 (bit 9 = 0x0200), avg_ma=5 */
    auto sf = make_sample(100, 4195, 5, 0x0208, 25);
    battery_policy_ingest(&ctx, &sf);
    CHECK(ctx.state.charge_done && ctx.state.usb_present && !ctx.state.charging,
          "FC+100%+low taper current should classify as FULL");
    CHECK(ctx.state.level == BATTERY_LEVEL_FULL, "level should be FULL");
    CHECK(ctx.state.percent == 100, "full percent should be 100");
}

void test_low_and_critical_policy_never_interrupts_story_for_low()
{
    battery_policy_ctx_t ctx;
    battery_policy_init(&ctx);

    /* Drop to 18% while a story is playing */
    auto sl = make_sample(18, 3620, -200, 0x0009, 10);
    battery_policy_ingest(&ctx, &sl);
    CHECK(ctx.state.level == BATTERY_LEVEL_LOW, "18% discharging is LOW");

    auto act_play = battery_policy_eval_actions(&ctx, APP_MODE_PLAYING, true);
    CHECK(!act_play.should_speak_low, "must NOT interrupt active story for low battery");
    CHECK(!act_play.block_new_stories, "low (18%) does not block stories");
    CHECK(act_play.block_ota, "low battery blocks OTA");

    /* Story ends -> IDLE -> speaks ONCE */
    auto act_idle1 = battery_policy_eval_actions(&ctx, APP_MODE_IDLE, false);
    CHECK(act_idle1.should_speak_low, "should speak low battery once when idle");

    auto act_idle2 = battery_policy_eval_actions(&ctx, APP_MODE_IDLE, false);
    CHECK(!act_idle2.should_speak_low, "must NOT repeat low-battery speech in same cycle");

    /* Drop to critical 6% */
    for (int i = 0; i < 6; i++) {
        auto sk = make_sample(6, 3480, -210, 0x0009, 30 + i * 15);
        battery_policy_ingest(&ctx, &sk);
    }
    CHECK(ctx.state.level == BATTERY_LEVEL_CRITICAL, "6% discharging is CRITICAL");

    auto act_crit = battery_policy_eval_actions(&ctx, APP_MODE_PLAYING, true);
    CHECK(act_crit.should_save_state, "critical triggers NVS state save once");
    CHECK(act_crit.block_new_stories, "critical blocks new story starts");
    CHECK(!act_crit.should_stop_story_brownout, "6% at 3.48V still finishes current story cleanly");

    /* Severe drop to 3% / 3.31V stops story to prevent brownout */
    for (int i = 0; i < 5; i++) {
        auto sb = make_sample(3, 3310, -220, 0x0009, 150 + i * 15);
        battery_policy_ingest(&ctx, &sb);
    }
    auto act_brownout = battery_policy_eval_actions(&ctx, APP_MODE_PLAYING, true);
    CHECK(act_brownout.should_stop_story_brownout, "3%/3.31V stops active story to prevent brownout");

    /* Plug in USB charger -> clears critical/low warnings and blocks */
    auto schg = make_sample(10, 3780, 320, 0x0008, 250);
    battery_policy_ingest(&ctx, &schg);
    CHECK(ctx.state.level == BATTERY_LEVEL_CHARGING, "plugging USB clears critical");
    auto act_chg = battery_policy_eval_actions(&ctx, APP_MODE_IDLE, false);
    CHECK(!act_chg.block_new_stories && !act_chg.block_ota, "charging lifts blocks");
}

void test_post_sleep_zero_current_on_battery_not_charging()
{
    battery_policy_ctx_t ctx;
    battery_policy_init(&ctx);

    /* Right after waking from 5h light sleep on battery: 84%, 4073 mV, avg=0 mA, DSG=0.
     * Must stay on battery (not falsely reported as USB charging). */
    auto s_wake = make_sample(84, 4073, 0, 0x0008, 10);
    battery_policy_ingest(&ctx, &s_wake);
    CHECK(!ctx.state.charging && !ctx.state.usb_present,
          "resting 84%/4073mV/0mA after light sleep must not classify as charging");
    CHECK(ctx.state.level == BATTERY_LEVEL_NORMAL, "level must be NORMAL");
}

} // namespace

int main()
{
    test_no_battery_usb_only();
    test_smoothing_eliminates_1pct_jitter();
    test_charging_and_full_detection();
    test_low_and_critical_policy_never_interrupts_story_for_low();
    test_post_sleep_zero_current_on_battery_not_charging();
    if (g_failures == 0) {
        std::printf("ALL BATTERY POLICY TESTS PASSED\n");
        return 0;
    }
    std::fprintf(stderr, "%d FAILURE(S)\n", g_failures);
    return 1;
}
