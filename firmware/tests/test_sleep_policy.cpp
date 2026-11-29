/* SPDX-License-Identifier: Apache-2.0
 * Host unit test + timestamped state-transition trace for firmware/main/sleep_policy.h.
 *
 * Verifies:
 *  1. Story at night (TTS intro -> pre-buffer -> playing -> inter-chunk buffering ->
 *     paused -> resumed -> running past sleep_timer_minutes) NEVER enters APP_MODE_SLEEP
 *     and NEVER shows FACE_VISUAL_SLEEPING (closed-eyes + zZz).
 *  2. All non-idle activities at night (listening, thinking, active task, pending task
 *     even when mode is IDLE, switch-confirm modal, parent screen, OTA, reject, result,
 *     no_carrots) block sleep and closed-eyes face.
 *  3. After story ends at night, device becomes truly idle, touch resets the idle timer,
 *     and after sleep_timer_minutes of true idle it transitions IDLE -> SLEEP.
 *  4. Daytime idle transitions IDLE (awake) -> SLEEP (closed eyes + zZz) after timer.
 *  5. Voice sleep_timer override never cuts off a running story; counts only once idle.
 *  6. sleep_timer_minutes == 0 disables sleep transition.
 *  7. Defense-in-depth wakes SLEEP immediately if audio or a task is active.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "sleep_policy.h"

namespace {

int g_failures = 0;

#define CHECK(cond, msg)                                                                  \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));        \
            g_failures++;                                                                 \
        }                                                                                 \
    } while (0)

const char *mode_str(app_mode_t m)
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

const char *face_str(face_visual_kind_t f)
{
    switch (f) {
    case FACE_VISUAL_SLEEPING:      return "SLEEPING(closed+zzz)";
    case FACE_VISUAL_IDLE_AWAKE:    return "IDLE_AWAKE";
    case FACE_VISUAL_TALKING_NIGHT: return "TALKING_NIGHT(half+lipsync)";
    case FACE_VISUAL_TALKING_DAY:   return "TALKING_DAY(open+lipsync)";
    case FACE_VISUAL_OTHER_ACTIVE:  return "OTHER_ACTIVE";
    default:                        return "UNKNOWN";
    }
}

struct Sim {
    app_mode_t mode = APP_MODE_IDLE;
    bool audio_active = false;
    bool play_paused = false;
    bool active_task = false;
    bool pending_task = false;
    bool switch_confirm_open = false;
    day_slot_t slot = DAY_SLOT_NIGHT;
    int cfg_sleep_minutes = 5;
    int override_minutes = 0;
    int64_t now_us = 0;
    int64_t idle_since_us = 0;
    int64_t last_touch_us = 0;
    int64_t sleep_deadline_us = 0;

    sleep_activity_t activity() const
    {
        sleep_activity_t a = {};
        a.mode = mode;
        a.audio_active = audio_active;
        a.active_task = active_task;
        a.pending_task = pending_task;
        a.switch_confirm_open = switch_confirm_open;
        return a;
    }

    face_visual_kind_t tick(int64_t at_sec, const char *label)
    {
        now_us = at_sec * 1000000LL;
        app_mode_t prev = mode;
        sleep_activity_t act = activity();
        sleep_timer_eval_t ev = sleep_policy_eval_timer(
            &act, now_us, idle_since_us, last_touch_us, cfg_sleep_minutes, override_minutes);
        mode = ev.next_mode;
        idle_since_us = ev.next_idle_since_us;
        sleep_deadline_us = ev.next_sleep_deadline_us;
        override_minutes = ev.next_override_minutes;

        act = activity();
        face_visual_kind_t face = sleep_policy_select_face(&act, slot, play_paused);
        std::printf("[t=%04llds] %-34s mode=%s->%-8s busy=%d audio=%d face=%-28s dl=%llds\n",
                    (long long)at_sec,
                    label,
                    mode_str(prev),
                    mode_str(mode),
                    sleep_policy_is_busy(&act) ? 1 : 0,
                    audio_active ? 1 : 0,
                    face_str(face),
                    (long long)(sleep_deadline_us / 1000000LL));
        return face;
    }

    void set_mode(app_mode_t m)
    {
        if (m != mode) {
            mode = m;
            idle_since_us = 0;
            sleep_deadline_us = 0;
            if (m == APP_MODE_IDLE) {
                last_touch_us = now_us;
            }
        }
    }

    void touch(int64_t at_sec)
    {
        now_us = at_sec * 1000000LL;
        last_touch_us = now_us;
    }
};

void test_story_at_night_then_idle_sleep()
{
    std::printf("\n=== Scenario 1: Night story (12 min) with 5-min sleep timer, then idle -> sleep ===\n");
    Sim s;
    s.slot = DAY_SLOT_NIGHT;
    s.cfg_sleep_minutes = 5;

    /* 0s: Boot in night IDLE -> night idle face, timer armed for t=300s */
    auto f = s.tick(0, "boot_idle_night");
    CHECK(s.mode == APP_MODE_IDLE, "starts in idle");
    CHECK(f == FACE_VISUAL_SLEEPING, "night truly-idle shows night closed-eyes + zZz");
    CHECK(s.sleep_deadline_us == 300LL * 1000000LL, "idle deadline armed at +300s");

    /* 10s: Child taps -> LISTENING */
    s.touch(10);
    s.set_mode(APP_MODE_LISTENING);
    f = s.tick(10, "tap_listening");
    CHECK(s.mode == APP_MODE_LISTENING, "in listening");
    CHECK(f == FACE_VISUAL_OTHER_ACTIVE, "listening is awake (not sleeping)");
    CHECK(s.sleep_deadline_us == 0, "listening clears sleep deadline");

    /* 14s: THINKING */
    s.set_mode(APP_MODE_THINKING);
    f = s.tick(14, "thinking");
    CHECK(f == FACE_VISUAL_OTHER_ACTIVE, "thinking is awake");

    /* 16s: TTS intro queued + playing */
    s.audio_active = true;
    s.set_mode(APP_MODE_PLAYING);
    f = s.tick(16, "tts_intro_night");
    CHECK(s.mode == APP_MODE_PLAYING, "in playing for TTS");
    CHECK(f == FACE_VISUAL_TALKING_NIGHT, "night TTS shows awake talking face (no closed eyes)");
    CHECK(s.sleep_deadline_us == 0, "TTS has no sleep deadline");

    /* 20s: Inter-chunk / TTS-to-story buffering (audio_active still true) */
    f = s.tick(20, "buffering_between_chunks");
    CHECK(s.mode == APP_MODE_PLAYING, "stays playing during buffering");
    CHECK(f == FACE_VISUAL_TALKING_NIGHT, "buffering stays awake talking face");

    /* 320s (> 5-min sleep_timer_minutes!): story STILL playing at night! */
    f = s.tick(320, "story_playing_past_5m_timer");
    CHECK(s.mode == APP_MODE_PLAYING, "story MUST NOT enter sleep at 5m");
    CHECK(f == FACE_VISUAL_TALKING_NIGHT, "story past 5m MUST NOT show sleeping face");
    CHECK(s.sleep_deadline_us == 0, "sleep timer does not count mid-story");

    /* 400s: Story paused for 6 minutes (beyond 5-min timer!) */
    s.touch(400);
    s.play_paused = true;
    f = s.tick(400, "story_paused_start");
    CHECK(f == FACE_VISUAL_TALKING_DAY, "paused story shows open awake eyes");
    f = s.tick(760, "story_paused_after_6m");
    CHECK(s.mode == APP_MODE_PLAYING, "paused story does not enter sleep");
    CHECK(f != FACE_VISUAL_SLEEPING, "paused story never shows sleeping face");

    /* 770s: Story resumed and finishes at 900s */
    s.touch(770);
    s.play_paused = false;
    f = s.tick(770, "story_resumed");
    CHECK(f == FACE_VISUAL_TALKING_NIGHT, "resumed night story awake/talking");

    /* 900s: Story finishes cleanly -> audio_active=false, mode=IDLE */
    s.audio_active = false;
    s.set_mode(APP_MODE_IDLE);
    f = s.tick(900, "story_finished_truly_idle");
    CHECK(s.mode == APP_MODE_IDLE, "returns to idle after story");
    CHECK(f == FACE_VISUAL_SLEEPING, "night truly-idle shows night closed-eyes face");
    CHECK(s.sleep_deadline_us == 1200LL * 1000000LL, "idle sleep timer starts at 900s -> 1200s");

    /* 1100s: Touch during idle resets timer from 1100s -> 1400s */
    s.touch(1100);
    f = s.tick(1100, "touch_resets_idle_timer");
    CHECK(s.mode == APP_MODE_IDLE, "touch keeps idle");
    CHECK(s.sleep_deadline_us == 1400LL * 1000000LL, "touch pushed deadline to 1400s");

    /* 1205s: Original deadline passes -> still IDLE because touch reset it! */
    f = s.tick(1205, "past_old_deadline_still_idle");
    CHECK(s.mode == APP_MODE_IDLE, "still idle after original deadline");

    /* 1399s: 1 second before new deadline -> still IDLE */
    f = s.tick(1399, "1s_before_sleep_deadline");
    CHECK(s.mode == APP_MODE_IDLE, "still idle 1s before deadline");

    /* 1400s: Idle timer expires -> APP_MODE_SLEEP */
    f = s.tick(1400, "idle_timer_expired_sleep");
    CHECK(s.mode == APP_MODE_SLEEP, "enters APP_MODE_SLEEP after 5m truly idle");
    CHECK(f == FACE_VISUAL_SLEEPING, "sleeping face in APP_MODE_SLEEP");
}

void test_all_activities_block_night_sleep()
{
    std::printf("\n=== Scenario 2: Every activity at night blocks sleep & closed-eyes face ===\n");
    const struct {
        const char *name;
        app_mode_t mode;
        bool audio;
        bool act_task;
        bool pend_task;
        bool confirm;
    } cases[] = {
        {"listening",            APP_MODE_LISTENING,    false, false, false, false},
        {"thinking",             APP_MODE_THINKING,     false, false, false, false},
        {"story_playing",        APP_MODE_PLAYING,      true,  false, false, false},
        {"tts_while_mode_idle",  APP_MODE_IDLE,         true,  false, false, false},
        {"reject_screen",        APP_MODE_REJECT,       false, false, false, false},
        {"active_task",          APP_MODE_TASK_ACTIVE,  false, true,  false, false},
        {"pending_task_mode",    APP_MODE_TASK_PENDING, false, false, true,  false},
        {"pending_task_in_idle", APP_MODE_IDLE,         false, false, true,  false},
        {"task_result",          APP_MODE_TASK_RESULT,  false, false, false, false},
        {"no_carrots",           APP_MODE_NO_CARROTS,   false, false, false, false},
        {"switch_confirm_modal", APP_MODE_PLAYING,      true,  false, false, true},
        {"parent_screen",        APP_MODE_PARENT_HOME,  false, false, false, false},
        {"ota_in_progress",      APP_MODE_OTA,          false, false, false, false},
    };

    for (const auto &c : cases) {
        Sim s;
        s.slot = DAY_SLOT_NIGHT;
        s.cfg_sleep_minutes = 1;
        s.mode = c.mode;
        s.audio_active = c.audio;
        s.active_task = c.act_task;
        s.pending_task = c.pend_task;
        s.switch_confirm_open = c.confirm;
        auto f = s.tick(600, c.name);
        CHECK(s.mode != APP_MODE_SLEEP, c.name);
        CHECK(f != FACE_VISUAL_SLEEPING, c.name);
        CHECK(s.sleep_deadline_us == 0, c.name);
    }
}

void test_daytime_idle_to_sleep_and_voice_override()
{
    std::printf("\n=== Scenario 3: Daytime story -> idle (awake) -> sleep, plus voice override & disable ===\n");
    Sim s;
    s.slot = DAY_SLOT_AFTERNOON;
    s.cfg_sleep_minutes = 5;

    /* Voice sleep_timer override (2 min) set during a 10-min story: MUST NOT cut off story! */
    s.audio_active = true;
    s.mode = APP_MODE_PLAYING;
    s.override_minutes = 2;
    auto f = s.tick(10, "day_story_voice_override_2m");
    CHECK(f == FACE_VISUAL_TALKING_DAY, "day story shows open awake talking face");

    f = s.tick(600, "day_story_still_playing_at_10m");
    CHECK(s.mode == APP_MODE_PLAYING, "voice 2m override MUST NOT cut off story at 10m");
    CHECK(s.override_minutes == 2, "voice override preserved until idle");

    /* Story ends at 600s -> daytime IDLE is awake, timer counts 2 min -> 720s */
    s.audio_active = false;
    s.set_mode(APP_MODE_IDLE);
    f = s.tick(600, "day_story_ended_idle_awake");
    CHECK(s.mode == APP_MODE_IDLE, "day idle");
    CHECK(f == FACE_VISUAL_IDLE_AWAKE, "day idle is awake");
    CHECK(s.sleep_deadline_us == 720LL * 1000000LL, "2m override armed at 600s -> 720s");

    f = s.tick(720, "day_idle_2m_expired_sleep");
    CHECK(s.mode == APP_MODE_SLEEP, "daytime enters SLEEP after 2m idle");
    CHECK(f == FACE_VISUAL_SLEEPING, "APP_MODE_SLEEP shows closed-eyes + zZz");
    CHECK(s.override_minutes == 0, "override cleared after entering sleep");

    /* Defense-in-depth: if audio becomes active while in SLEEP, immediately wakes! */
    s.audio_active = true;
    f = s.tick(725, "audio_wakes_sleep_defense");
    CHECK(s.mode == APP_MODE_PLAYING, "audio wakes out of APP_MODE_SLEEP");
    CHECK(f == FACE_VISUAL_TALKING_DAY, "never sleeping face while audio active");

    /* sleep_timer_minutes == 0 disables sleep */
    s.audio_active = false;
    s.cfg_sleep_minutes = 0;
    s.set_mode(APP_MODE_IDLE);
    f = s.tick(730, "timer_disabled_idle");
    f = s.tick(99999, "timer_disabled_long_idle");
    CHECK(s.mode == APP_MODE_IDLE, "cfg=0 never enters sleep");
    CHECK(s.sleep_deadline_us == 0, "cfg=0 has no deadline");
}

} // namespace

int main()
{
    test_story_at_night_then_idle_sleep();
    test_all_activities_block_night_sleep();
    test_daytime_idle_to_sleep_and_voice_override();

    if (g_failures > 0) {
        std::fprintf(stderr, "\nFAILED: %d assertion(s) failed\n", g_failures);
        return 1;
    }
    std::printf("\nALL SLEEP POLICY TESTS PASSED!\n");
    return 0;
}
