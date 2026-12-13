/* SPDX-License-Identifier: Apache-2.0
 * Tap-to-Talk + Auto-VAD (beep settle delay, DC-removed AC RMS, adaptive noise floor,
 * false-start rejection, speech-evidence send gate, on-device trim, gentle PCM makeup gain,
 * instant ack chime, auto re-listen on "didn't hear" and per-turn timing telemetry). */
#include "voice_vad.h"

#include <atomic>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "app_state.h"
#include "audio_hw.h"
#include "audio_player.h"
#include "battery_mgr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "mission_mgr.h"
#include "net_client.h"
#include "power_mgr.h"

static const char *TAG = "voice_vad";

namespace {

constexpr uint32_t kSampleRate = 16000;
constexpr uint32_t kMaxSec = 12;
constexpr size_t kWavHdrBytes = 44;
constexpr size_t kChunkSamples = 320; /* 20 ms @ 16 kHz */
constexpr size_t kMaxSamples = kSampleRate * kMaxSec;
constexpr size_t kWavBufCap = kWavHdrBytes + kMaxSamples * sizeof(int16_t);

constexpr uint32_t kPostBeepDelayMs = 140; /* let speaker beep reverberation decay */
constexpr int kAdcFlushFrames = 6;         /* 120 ms ES7210 ADC DC-settling flush */
constexpr uint32_t kNoiseFloorMs = 160;    /* 8 frames ambient noise floor calibration */
constexpr uint32_t kWaitSpeechMs = 4500;   /* max wait before child starts speaking */
constexpr uint32_t kMinManualSendMs = 400; /* 2nd tap always sends if >= 0.4s captured */
constexpr uint32_t kMinSpeechMs = 300;     /* min detected speech before auto silence stop */
constexpr int kStartFrames = 3;            /* 60 ms of consecutive energy confirms speech start */
constexpr uint32_t kLongPhraseMs = 800;    /* after this much speech ... */
constexpr uint32_t kShortSilenceMs = 700;  /* ... a 700 ms pause ends the turn (vs vad_silence_ms) */
constexpr uint32_t kFalseStartSilenceMs = 600; /* <300 ms "speech" then 600 ms quiet = noise burst */
constexpr uint32_t kFalseStartGraceMs = 2500;  /* keep waiting this long after a discarded burst */
constexpr uint32_t kMaxUtterMs = 7000;     /* hard cap from speech start (commands are short) */
constexpr uint32_t kMinWeakVoicedMs = 240; /* manual stop sends only with >= 240 ms of voice energy */
constexpr uint32_t kTrimPadLeadMs = 300;   /* audio kept before speech start when trimming */
constexpr uint32_t kTrimPadTailMs = 300;   /* audio kept after last speech frame when trimming */

uint8_t *s_wav_buf = nullptr;
TaskHandle_t s_vad_task = nullptr;
std::atomic<bool> s_manual_stop{false};
std::atomic<bool> s_busy{false};
std::atomic<bool> s_next_story_req{false};
std::atomic<bool> s_next_free_preview{false};
std::atomic<bool> s_prev_story_req{false}; /* swipe-right: replay the story heard before this one */
std::atomic<bool> s_was_playing_before_vad{false};
std::atomic<bool> s_auto_retry_pending{false};
std::atomic<bool> s_debug_voice_test_req{false};
voice_debug_test_result_t s_debug_test_res = {};

struct ActivePowerGuard {
    ActivePowerGuard() { power_mgr_acquire_active(); }
    ~ActivePowerGuard() { power_mgr_release_active(); }
};

char s_last_story_id[48] = {};
char s_last_story_title[160] = {};
char s_last_story_url[128] = {};
char s_prev_story_id[48] = {};
char s_prev_story_title[160] = {};
char s_prev_story_url[128] = {};

inline void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
}

inline void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

void write_wav_header(uint8_t *hdr, uint32_t data_bytes)
{
    memcpy(hdr + 0, "RIFF", 4);
    put_le32(hdr + 4, 36 + data_bytes);
    memcpy(hdr + 8, "WAVE", 4);
    memcpy(hdr + 12, "fmt ", 4);
    put_le32(hdr + 16, 16);
    put_le16(hdr + 20, 1);
    put_le16(hdr + 22, 1);
    put_le32(hdr + 24, kSampleRate);
    put_le32(hdr + 28, kSampleRate * 2);
    put_le16(hdr + 32, 2);
    put_le16(hdr + 34, 16);
    memcpy(hdr + 36, "data", 4);
    put_le32(hdr + 40, data_bytes);
}

/* Compute DC-removed AC RMS and peak amplitude for a 20 ms frame. */
float compute_ac_rms_and_peak(const int16_t *pcm, size_t count, int32_t *peak_out)
{
    if (count == 0) {
        if (peak_out) *peak_out = 0;
        return 0.0f;
    }
    double sum = 0.0;
    for (size_t i = 0; i < count; i++) {
        sum += (double)pcm[i];
    }
    double mean = sum / (double)count;

    double sum_sq = 0.0;
    int32_t peak = 0;
    for (size_t i = 0; i < count; i++) {
        double ac = (double)pcm[i] - mean;
        sum_sq += ac * ac;
        int32_t av = (int32_t)fabs(ac);
        if (av > peak) peak = av;
    }
    if (peak_out) *peak_out = peak;
    return sqrtf((float)(sum_sq / (double)count));
}

uint8_t rms_to_ui_level(float rms)
{
    float norm = rms / 3600.0f;
    if (norm < 0.0f) norm = 0.0f;
    if (norm > 1.0f) norm = 1.0f;
    int lvl = (int)(sqrtf(norm) * 100.0f + 0.5f);
    if (lvl > 100) lvl = 100;
    return (uint8_t)lvl;
}

/* Remove DC bias and apply gentle digital makeup gain (up to 4x) for soft child voices. */
void normalize_pcm_for_asr(int16_t *pcm, size_t samples)
{
    if (!pcm || samples == 0) return;
    double sum = 0.0;
    for (size_t i = 0; i < samples; i++) sum += (double)pcm[i];
    int32_t dc = (int32_t)(sum / (double)samples);

    int32_t max_abs = 0;
    for (size_t i = 0; i < samples; i++) {
        int32_t v = (int32_t)pcm[i] - dc;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        pcm[i] = (int16_t)v;
        int32_t av = v < 0 ? -v : v;
        if (av > max_abs) max_abs = av;
    }

    if (max_abs > 150 && max_abs < 12000) {
        float gain = 16000.0f / (float)max_abs;
        if (gain > 4.0f) gain = 4.0f;
        for (size_t i = 0; i < samples; i++) {
            float scaled = (float)pcm[i] * gain;
            if (scaled > 32767.0f) scaled = 32767.0f;
            if (scaled < -32768.0f) scaled = -32768.0f;
            pcm[i] = (int16_t)scaled;
        }
    }
}

void remember_story(const char *id, const char *title, const char *url)
{
    if (url && url[0]) {
        /* Keep a 1-deep history so a swipe-right can go back to the previous story. */
        if (s_last_story_url[0] && strcmp(s_last_story_url, url) != 0) {
            utf8_copy(s_prev_story_id, sizeof(s_prev_story_id), s_last_story_id);
            utf8_copy(s_prev_story_title, sizeof(s_prev_story_title), s_last_story_title);
            utf8_copy(s_prev_story_url, sizeof(s_prev_story_url), s_last_story_url);
        }
        utf8_copy(s_last_story_id, sizeof(s_last_story_id), id ? id : "");
        utf8_copy(s_last_story_title, sizeof(s_last_story_title), title ? title : "");
        utf8_copy(s_last_story_url, sizeof(s_last_story_url), url);
    }
}

void handle_next_story_action(const char *tts_url, bool free_preview)
{
    if (battery_mgr_is_critical()) {
        app_state_set_notice("Pin quá yếu (<8%)! Cắm sạc cho Thỏ nhé!", 5000);
        device_config_t cfg;
        app_state_get_config(&cfg);
        if (cfg.low_battery_tts_url[0]) {
            audio_player_play_sequence(cfg.low_battery_tts_url, "", "", "", false);
        } else {
            mission_mgr_play_chime(MISSION_CHIME_ENCOURAGE);
            app_state_set_mode(APP_MODE_IDLE);
        }
        return;
    }
    voice_turn_result_t next_res = {};
    if (net_client_post_next_story(s_last_story_id, free_preview, &next_res)) {
        if (next_res.blocked_reason[0]) {
            app_state_set_reply("", next_res.reply_text);
            app_state_set_mode(APP_MODE_NO_CARROTS);
            if (next_res.tts_url[0]) {
                audio_player_play_sequence(next_res.tts_url, "", "", "", false);
            } else {
                mission_mgr_play_chime(MISSION_CHIME_ENCOURAGE);
            }
            return;
        }
        if (next_res.has_story) {
            remember_story(next_res.story_id, next_res.story_title, next_res.story_audio_url);
            const char *intro_tts = (tts_url && tts_url[0]) ? tts_url : next_res.tts_url;
            audio_player_play_sequence(
                intro_tts, next_res.story_id, next_res.story_audio_url, next_res.story_title, false);
            return;
        }
    }
    if (tts_url && tts_url[0]) {
        audio_player_play_sequence(tts_url, "", "", "", false);
    } else {
        app_state_set_notice("Bé hãy nói tên chuyện mới nha!", 2500);
        app_state_set_mode(APP_MODE_IDLE);
    }
}

void dispatch_voice_result(const voice_turn_result_t &res, bool was_playing)
{
    app_state_set_reply(res.transcript, res.reply_text);
    ESP_LOGI(TAG, "Turn result: safe=%d action=%s blocked='%s' transcript='%s'",
             res.safe ? 1 : 0, res.action, res.blocked_reason, res.transcript);

    if (res.blocked_reason[0]) {
        app_state_set_mode(APP_MODE_NO_CARROTS);
        if (res.tts_url[0]) {
            audio_player_play_sequence(res.tts_url, "", "", "", false);
        } else {
            mission_mgr_play_chime(MISSION_CHIME_ENCOURAGE);
        }
        return;
    }

    if (!res.safe || strcmp(res.action, "reject") == 0) {
        audio_player_play_sequence(res.tts_url, "", "", "", true);
        return;
    }

    if (strcmp(res.action, "play_story") == 0 && res.has_story) {
        if (battery_mgr_is_critical()) {
            app_state_set_notice("Pin quá yếu (<8%)! Cắm sạc cho Thỏ nhé!", 5000);
            device_config_t cfg;
            app_state_get_config(&cfg);
            if (cfg.low_battery_tts_url[0]) {
                audio_player_play_sequence(cfg.low_battery_tts_url, "", "", "", false);
            } else {
                mission_mgr_play_chime(MISSION_CHIME_ENCOURAGE);
                app_state_set_mode(APP_MODE_IDLE);
            }
            return;
        }
        if (!was_playing) {
            app_state_reset_story_turn(false);
        } else {
            /* Voice-initiated story change while already listening */
            device_config_t cfg;
            app_state_get_config(&cfg);
            story_turn_state_t st;
            app_state_get_story_turn(&st);
            int free_sec = cfg.preview_free_sec > 0 ? cfg.preview_free_sec : 30;
            int max_prev = cfg.max_previews_per_turn >= 0 ? cfg.max_previews_per_turn : 3;
            if ((int)(st.elapsed_play_ms / 1000LL) < free_sec && st.previews_used < max_prev) {
                app_state_inc_story_preview();
            } else {
                app_state_reset_story_turn(false);
            }
        }
        remember_story(res.story_id, res.story_title, res.story_audio_url);
        audio_player_play_sequence(
            res.tts_url, res.story_id, res.story_audio_url, res.story_title, false);
        return;
    }

    if (strcmp(res.action, "volume_up") == 0 || strcmp(res.action, "volume_down") == 0) {
        int delta = res.volume_delta != 0
                        ? res.volume_delta
                        : (strcmp(res.action, "volume_up") == 0 ? 15 : -15);
        audio_player_adjust_volume(delta);
        audio_player_play_sequence(
            res.tts_url, s_last_story_id, s_last_story_url, s_last_story_title, false);
        return;
    }

    if (strcmp(res.action, "sleep_timer") == 0) {
        device_config_t cfg;
        app_state_get_config(&cfg);
        int mins = res.sleep_minutes > 0 ? res.sleep_minutes
                                         : (cfg.sleep_timer_minutes > 0 ? cfg.sleep_timer_minutes : 20);
        app_state_set_sleep_timer_minutes(mins);
        char msg[64];
        snprintf(msg, sizeof(msg), "Hẹn giờ ngủ: %d phút", mins);
        app_state_set_notice(msg, 3000);
        audio_player_play_sequence(
            res.tts_url, s_last_story_id, s_last_story_url, s_last_story_title, false);
        return;
    }

    if (strcmp(res.action, "next") == 0) {
        bool allow_free = false;
        if (was_playing) {
            device_config_t cfg;
            app_state_get_config(&cfg);
            story_turn_state_t st;
            app_state_get_story_turn(&st);
            int free_sec = cfg.preview_free_sec > 0 ? cfg.preview_free_sec : 30;
            int max_prev = cfg.max_previews_per_turn >= 0 ? cfg.max_previews_per_turn : 3;
            if ((int)(st.elapsed_play_ms / 1000LL) < free_sec && st.previews_used < max_prev) {
                app_state_inc_story_preview();
                allow_free = true;
            } else {
                app_state_reset_story_turn(false);
            }
        } else {
            app_state_reset_story_turn(false);
        }
        handle_next_story_action(res.tts_url, allow_free);
        return;
    }

    if (strcmp(res.action, "resume") == 0 && s_last_story_url[0]) {
        audio_player_play_sequence(
            res.tts_url, s_last_story_id, s_last_story_url, s_last_story_title, false);
        return;
    }

    if (strcmp(res.action, "pause") == 0) {
        audio_player_play_sequence(res.tts_url, "", "", "", false);
        return;
    }

    audio_player_play_sequence(res.tts_url, "", "", "", false);
}

/* Device half of the per-turn timing line: waits for first audio out, then reports to backend. */
struct TurnMetrics {
    char turn_id[16];
    uint32_t capture_ms;
    uint32_t speech_ms;
    char stop_reason[12];
    uint32_t wav_bytes;
    uint32_t post_ms;
    int64_t stop_us;
    int64_t resp_us;
};

void turn_metrics_task(void *arg)
{
    auto *m = (TurnMetrics *)arg;
    int64_t first_us = 0;
    for (int i = 0; i < 150; i++) { /* up to 15 s for TTS/story to start */
        first_us = audio_player_first_audio_us();
        if (first_us > 0) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    long resp_to_audio = first_us > 0 ? (long)((first_us - m->resp_us) / 1000) : -1;
    long stop_to_audio = first_us > 0 ? (long)((first_us - m->stop_us) / 1000) : -1;
    ESP_LOGI(TAG, "turn_device id=%s capture=%lums speech=%lums stop=%s wav=%luB post=%lums resp_to_audio=%ldms stop_to_audio=%ldms",
             m->turn_id, (unsigned long)m->capture_ms, (unsigned long)m->speech_ms, m->stop_reason,
             (unsigned long)m->wav_bytes, (unsigned long)m->post_ms, resp_to_audio, stop_to_audio);

    char body[320];
    snprintf(body, sizeof(body),
             "{\"turn_id\":\"%s\",\"fw\":\"%s\",\"capture_ms\":%lu,\"speech_ms\":%lu,\"stop_reason\":\"%s\","
             "\"wav_bytes\":%lu,\"post_ms\":%lu,\"resp_to_audio_ms\":%ld,\"stop_to_audio_ms\":%ld}",
             m->turn_id, STORY_PAL_APP_VERSION, (unsigned long)m->capture_ms, (unsigned long)m->speech_ms,
             m->stop_reason, (unsigned long)m->wav_bytes, (unsigned long)m->post_ms, resp_to_audio, stop_to_audio);
    char resp[64];
    int status = 0;
    net_client_post_json("/api/device/turn_metrics", body, 3000, resp, sizeof(resp), &status);
    heap_caps_free(m);
    vTaskDeleteWithCaps(nullptr);
}

void ack_chime_task(void *)
{
    audio_hw_play_ack(app_state_get_volume());
    vTaskDeleteWithCaps(nullptr);
}

void vad_task(void *)
{
    int16_t discard[kChunkSamples];

    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        s_busy.store(true);
        s_manual_stop.store(false);
        ActivePowerGuard pwr_guard;
        bool auto_retry = s_auto_retry_pending.exchange(false);

        if (s_debug_voice_test_req.exchange(false)) {
            voice_debug_test_result_t tr = {};
            tr.ran = true;
            net_client_voice_prepare(); /* same warm-up as a real tap-to-talk */
            if (!net_client_wait_wifi_ready(10000) || !s_wav_buf) {
                utf8_copy(tr.err, sizeof(tr.err), !s_wav_buf ? "no_psram" : "wifi_down");
            } else {
                audio_player_stop_sync();
                app_state_set_mode(APP_MODE_LISTENING);
                if (!audio_hw_acquire_mic(kSampleRate, 1500)) {
                    utf8_copy(tr.err, sizeof(tr.err), "mic_acquire_fail");
                } else {
                    auto *pcm_t = (int16_t *)(s_wav_buf + kWavHdrBytes);
                    size_t got_total = 0;
                    /* Capture 2.0 s (100 x 20ms frames = 64 KB WAV, realistic voice turn size) from ES7210 mic. */
                    for (int i = 0; i < 100; i++) {
                        size_t g = 0;
                        esp_err_t rr = audio_hw_read_pcm(pcm_t + got_total, kChunkSamples, &g, 250);
                        if (rr != ESP_OK || g == 0) break;
                        got_total += g;
                    }
                    audio_hw_release_mic();
                    tr.mic_samples = (int)got_total;
                    if (got_total < kChunkSamples) {
                        utf8_copy(tr.err, sizeof(tr.err), "mic_read_fail");
                    } else {
                        /* Overlay a gentle 440 Hz tone on the captured buffer so WAV is non-silent
                         * for backend silence gate while validating real 64 KB ES7210 capture + upload. */
                        for (size_t i = 0; i < got_total; i++) {
                            float s = 2200.0f * sinf(6.2831853f * 440.0f * (float)i / (float)kSampleRate);
                            int32_t v = (int32_t)pcm_t[i] + (int32_t)s;
                            if (v > 32767) v = 32767;
                            if (v < -32768) v = -32768;
                            pcm_t[i] = (int16_t)v;
                        }
                        uint32_t dbytes = (uint32_t)(got_total * sizeof(int16_t));
                        write_wav_header(s_wav_buf, dbytes);
                        size_t wlen = kWavHdrBytes + dbytes;
                        app_state_set_mode(APP_MODE_THINKING);
                        voice_capture_meta_t meta = {};
                        meta.capture_ms = 2000;
                        meta.speech_ms = 2000;
                        meta.stop_reason = "debug_test";
                        meta.raw_bytes = (uint32_t)wlen;
                        voice_turn_result_t r = {};
                        int64_t t0 = esp_timer_get_time();
                        bool ok = net_client_post_voice_turn_ex(s_wav_buf, wlen, false, &meta, &r);
                        int64_t t_resp = esp_timer_get_time();
                        tr.post_ms = (int)((t_resp - t0) / 1000LL);
                        tr.prep_ms = net_client_last_voice_prep_ms();
                        tr.ok = ok;
                        utf8_copy(tr.action, sizeof(tr.action), r.action);
                        utf8_copy(tr.turn_id, sizeof(tr.turn_id), r.turn_id);
                        if (!ok) {
                            utf8_copy(tr.err, sizeof(tr.err), "post_failed");
                        } else if (r.tts_url[0]) {
                            /* Exercise real TTS playback + turn_metrics so resp_to_audio > 0 is verified! */
                            audio_player_play_sequence(r.tts_url, "", "", "", false);
                            auto *mt = (TurnMetrics *)heap_caps_calloc(1, sizeof(TurnMetrics), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                            if (mt) {
                                utf8_copy(mt->turn_id, sizeof(mt->turn_id), r.turn_id);
                                utf8_copy(mt->stop_reason, sizeof(mt->stop_reason), "debug_test");
                                mt->capture_ms = 2000;
                                mt->speech_ms = 2000;
                                mt->wav_bytes = (uint32_t)wlen;
                                mt->post_ms = (uint32_t)tr.post_ms;
                                mt->stop_us = t0;
                                mt->resp_us = t_resp;
                                if (xTaskCreatePinnedToCoreWithCaps(turn_metrics_task, "turn_metrics", 4096, mt, 2,
                                                                    nullptr, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
                                    heap_caps_free(mt);
                                }
                            }
                        }
                    }
                }
                if (!tr.ok || !audio_player_is_active()) {
                    app_state_set_mode(APP_MODE_IDLE);
                }
            }
            s_debug_test_res = tr;
            ESP_LOGI(TAG, "Debug voice test complete: ok=%d mic=%d post=%dms act=%s turn=%s err=%s",
                     tr.ok ? 1 : 0, tr.mic_samples, tr.post_ms, tr.action, tr.turn_id, tr.err);
            s_busy.store(false);
            continue;
        }

        if (s_next_story_req.exchange(false)) {
            bool free_prev = s_next_free_preview.exchange(false);
            bool want_prev = s_prev_story_req.exchange(false);
            if (battery_mgr_is_critical()) {
                app_state_set_notice("Pin quá yếu (<8%)! Cắm sạc cho Thỏ nhé!", 5000);
                mission_mgr_play_chime(MISSION_CHIME_ENCOURAGE);
                s_busy.store(false);
                continue;
            }
            audio_player_stop_sync();
            if (want_prev && s_prev_story_url[0]) {
                /* Local replay of the previous story (no backend round-trip). */
                char id[48], title[160], url[128];
                utf8_copy(id, sizeof(id), s_prev_story_id);
                utf8_copy(title, sizeof(title), s_prev_story_title);
                utf8_copy(url, sizeof(url), s_prev_story_url);
                remember_story(id, title, url); /* current becomes "previous" */
                ESP_LOGI(TAG, "Previous story: %s", id);
                audio_player_play_sequence("", id, url, title, false);
                s_busy.store(false);
                continue;
            }
            app_state_set_mode(APP_MODE_THINKING);
            handle_next_story_action("", free_prev);
            s_busy.store(false);
            continue;
        }

        /* Warm the backend link while the child speaks (Wi-Fi PS off, wait for re-association
         * after a wake, keep-alive TCP open) so the upload starts at full speed. */
        net_client_voice_prepare();
        if (!net_client_is_wifi_ready()) {
            /* Still re-associating after wake: listen anyway, the upload waits for the link. */
            app_state_set_notice("Đang kết nối Wi-Fi...", 1500);
        }

        if (!s_wav_buf) {
            app_state_set_notice("Thiếu bộ nhớ PSRAM", 2500);
            s_busy.store(false);
            continue;
        }

        /* 1. Stop any running MP3 playback cleanly before touching I2S1 */
        audio_player_stop_sync();

        /* 2. Cute beep feedback on speaker, release speaker + PA, then wait for room echo decay */
        audio_hw_play_beep(app_state_get_volume());
        vTaskDelay(pdMS_TO_TICKS(kPostBeepDelayMs));

        /* 3. Switch to LISTENING mode and open ES7210 mic with PA off */
        app_state_set_mic_level(0);
        app_state_set_mode(APP_MODE_LISTENING);

        if (!audio_hw_acquire_mic(kSampleRate, 1500)) {
            app_state_set_notice("Micro đang bận, thử lại nhé!", 2500);
            app_state_set_mode(APP_MODE_IDLE);
            s_busy.store(false);
            continue;
        }

        /* Flush 120 ms ES7210 ADC power-up / DC settling transient */
        for (int i = 0; i < kAdcFlushFrames && !s_manual_stop.load(); i++) {
            size_t got = 0;
            audio_hw_read_pcm(discard, kChunkSamples, &got, 150);
        }

        device_config_t cfg;
        app_state_get_config(&cfg);
        uint32_t vad_silence_ms = (uint32_t)(cfg.vad_silence_ms >= 500 ? cfg.vad_silence_ms : 1500);

        /* Map cfg.vad_threshold (default 0.025 -> ~150 AC RMS) cleanly to realistic ES7210 speech levels */
        float min_speech_thr = cfg.vad_threshold * 6000.0f;
        if (min_speech_thr < 90.0f) min_speech_thr = 90.0f;
        if (min_speech_thr > 420.0f) min_speech_thr = 420.0f;

        auto *pcm = (int16_t *)(s_wav_buf + kWavHdrBytes);
        size_t samples = 0;
        float noise_accum = 0.0f;
        int noise_frames = 0;
        float floor_rms = 60.0f;
        float speech_thr = min_speech_thr;

        bool speech_started = false;
        int consec_speech_frames = 0;
        int total_speech_frames = 0;
        int weak_voiced_frames = 0;
        int total_frames = 0;
        double sum_rms_all = 0.0;
        float max_rms_all = 0.0f;
        int32_t max_peak_all = 0;
        size_t speech_start_sample = 0; /* first sample of the confirmed speech run */
        size_t last_speech_end_sample = 0;
        uint32_t wait_deadline_ms = kWaitSpeechMs;
        const char *stop_reason = "max";

        uint32_t elapsed_ms = 0;
        uint32_t speech_ms = 0;
        uint32_t utter_ms = 0; /* time since confirmed speech start */
        uint32_t silence_ms = 0;
        float smooth_lvl = 0.0f;
        int read_errors = 0;

        while (samples + kChunkSamples <= kMaxSamples) {
            if (s_manual_stop.load()) {
                stop_reason = "manual";
                break;
            }
            size_t got = 0;
            esp_err_t r = audio_hw_read_pcm(pcm + samples, kChunkSamples, &got, 250);
            if (r != ESP_OK || got == 0) {
                read_errors++;
                if (read_errors >= 5) {
                    stop_reason = "err";
                    break;
                }
                continue;
            }
            read_errors = 0;

            int32_t frame_peak = 0;
            float rms = compute_ac_rms_and_peak(pcm + samples, got, &frame_peak);
            uint32_t frame_ms = (uint32_t)((got * 1000U) / kSampleRate);
            size_t frame_start = samples;
            samples += got;
            elapsed_ms += frame_ms;

            total_frames++;
            sum_rms_all += (double)rms;
            if (rms > max_rms_all) max_rms_all = rms;
            if (frame_peak > max_peak_all) max_peak_all = frame_peak;

            uint8_t raw_lvl = rms_to_ui_level(rms);
            smooth_lvl = raw_lvl > smooth_lvl
                             ? (smooth_lvl * 0.35f + raw_lvl * 0.65f)
                             : (smooth_lvl * 0.72f + raw_lvl * 0.28f);
            app_state_set_mic_level((uint8_t)smooth_lvl);

            /* Ambient noise floor calibration over first 160 ms (capped so transient never locks VAD) */
            if (elapsed_ms <= kNoiseFloorMs) {
                noise_accum += rms;
                noise_frames++;
                float raw_floor = noise_accum / (float)noise_frames;
                floor_rms = raw_floor;
                if (floor_rms < 25.0f) floor_rms = 25.0f;
                if (floor_rms > 320.0f) floor_rms = 320.0f;

                speech_thr = fmaxf(floor_rms * 2.1f + 45.0f, min_speech_thr);
                if (speech_thr > 550.0f) speech_thr = 550.0f;
                continue;
            }

            if (rms >= floor_rms * 1.8f + 30.0f) weak_voiced_frames++;

            if (rms >= speech_thr) {
                consec_speech_frames++;
                total_speech_frames++;
                /* A lone loud frame (tap, click, breath pop) neither starts speech nor resets
                 * the end-of-speech silence counter; 2+ consecutive frames do. */
                if (consec_speech_frames >= 2) {
                    silence_ms = 0;
                    last_speech_end_sample = samples;
                    if (!speech_started && consec_speech_frames >= kStartFrames) {
                        speech_started = true;
                        utter_ms = 0;
                        speech_ms = (uint32_t)consec_speech_frames * frame_ms;
                        size_t back = (size_t)consec_speech_frames * kChunkSamples;
                        speech_start_sample = frame_start + got > back ? frame_start + got - back : 0;
                        ESP_LOGI(TAG, "VAD speech start at %lums (rms=%.1f floor=%.1f thr=%.1f)",
                                 (unsigned long)elapsed_ms, rms, floor_rms, speech_thr);
                    } else if (speech_started) {
                        speech_ms += frame_ms;
                    }
                } else if (speech_started) {
                    silence_ms += frame_ms;
                }
            } else {
                consec_speech_frames = 0;
                /* Slowly track ambient level so a noisy room (fan/TV) still lets silence end the turn. */
                floor_rms = floor_rms * 0.97f + fminf(rms, speech_thr) * 0.03f;
                if (floor_rms < 25.0f) floor_rms = 25.0f;
                if (floor_rms > 320.0f) floor_rms = 320.0f;
                speech_thr = fminf(fmaxf(floor_rms * 2.1f + 45.0f, min_speech_thr), 550.0f);
                if (speech_started) silence_ms += frame_ms;
            }

            if (speech_started) {
                utter_ms += frame_ms;
                /* Long phrase already captured -> shorter end-of-speech pause is enough. */
                uint32_t need_silence = speech_ms >= kLongPhraseMs && vad_silence_ms > kShortSilenceMs
                                            ? kShortSilenceMs
                                            : vad_silence_ms;
                if (silence_ms >= need_silence && speech_ms >= kMinSpeechMs) {
                    ESP_LOGI(TAG, "VAD silence stop at %lums (speech=%lums silence=%lums need=%lums)",
                             (unsigned long)elapsed_ms, (unsigned long)speech_ms,
                             (unsigned long)silence_ms, (unsigned long)need_silence);
                    stop_reason = "silence";
                    break;
                }
                if (silence_ms >= kFalseStartSilenceMs && speech_ms < kMinSpeechMs) {
                    /* Too little speech before a long pause: it was a noise burst, not the child. */
                    ESP_LOGI(TAG, "VAD false start discarded at %lums (speech=%lums)",
                             (unsigned long)elapsed_ms, (unsigned long)speech_ms);
                    speech_started = false;
                    speech_ms = 0;
                    silence_ms = 0;
                    uint32_t ext = elapsed_ms + kFalseStartGraceMs;
                    if (ext > wait_deadline_ms) wait_deadline_ms = ext;
                    continue;
                }
                if (utter_ms >= kMaxUtterMs) {
                    ESP_LOGI(TAG, "VAD max utterance stop at %lums (speech=%lums)",
                             (unsigned long)elapsed_ms, (unsigned long)speech_ms);
                    stop_reason = "max";
                    break;
                }
            } else if (elapsed_ms >= wait_deadline_ms) {
                ESP_LOGI(TAG, "VAD wait timeout at %lums (floor=%.1f thr=%.1f max_rms=%.1f)",
                         (unsigned long)elapsed_ms, floor_rms, speech_thr, max_rms_all);
                stop_reason = "timeout";
                break;
            }
        }
        int64_t stop_us = esp_timer_get_time();

        /* 4. Always release ES7210 mic immediately before network I/O */
        audio_hw_release_mic();
        app_state_set_mic_level(0);

        bool manual_stopped = strcmp(stop_reason, "manual") == 0;
        float avg_rms_all = total_frames > 0 ? (float)(sum_rms_all / (double)total_frames) : 0.0f;
        ESP_LOGI(TAG,
                 "Capture summary: dur=%lums stop=%s floor_rms=%.1f thr=%.1f avg_rms=%.1f max_rms=%.1f peak=%ld speech=%lums speech_frames=%d weak_frames=%d",
                 (unsigned long)elapsed_ms, stop_reason, floor_rms, speech_thr, avg_rms_all, max_rms_all,
                 (long)max_peak_all, (unsigned long)speech_ms, total_speech_frames, weak_voiced_frames);

        /* Send only with real speech evidence. A tap on the face while listening (kids love
         * touching it) used to upload pure silence -> ~3 s round trip -> confusing reply. */
        bool weak_voice = weak_voiced_frames * 20 >= (int)kMinWeakVoicedMs;
        bool allow_send = (speech_started && speech_ms >= kMinSpeechMs / 2) ||
                          (manual_stopped && elapsed_ms >= kMinManualSendMs && weak_voice);

        if (!allow_send) {
            if (manual_stopped && elapsed_ms < kMinManualSendMs) {
                app_state_set_notice("Bé nói dài hơn một chút nha!", 2200);
            } else {
                app_state_set_notice("Thỏ chưa nghe thấy tiếng bé nói!", 2500);
            }
            app_state_set_mode(APP_MODE_IDLE);
            s_busy.store(false);
            continue;
        }

        /* Instant "heard you" feedback while the backend works (runs concurrently with upload). */
        app_state_set_mode(APP_MODE_THINKING);
        xTaskCreatePinnedToCoreWithCaps(ack_chime_task, "ack_chime", 3072, nullptr, 4,
                                        nullptr, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

        /* 5. Trim leading/trailing non-speech on device (smaller upload + less LLM audio). */
        size_t raw_samples = samples;
        size_t keep_from = 0;
        size_t keep_to = samples;
        if (speech_started) {
            size_t lead = (size_t)kSampleRate * kTrimPadLeadMs / 1000;
            size_t tail = (size_t)kSampleRate * kTrimPadTailMs / 1000;
            size_t start_ref = speech_start_sample > 0 ? speech_start_sample : 0;
            keep_from = start_ref > lead ? start_ref - lead : 0;
            if (last_speech_end_sample > 0 && last_speech_end_sample + tail < samples) {
                keep_to = last_speech_end_sample + tail;
            }
            if (keep_to <= keep_from + kSampleRate / 4) { /* never trim below 250 ms */
                keep_from = 0;
                keep_to = samples;
            }
        }
        if (keep_from > 0 || keep_to < samples) {
            memmove(pcm, pcm + keep_from, (keep_to - keep_from) * sizeof(int16_t));
            samples = keep_to - keep_from;
        }

        /* Remove DC, normalize gentle voice gain, package WAV & POST to Story Backend */
        normalize_pcm_for_asr(pcm, samples);
        uint32_t data_bytes = (uint32_t)(samples * sizeof(int16_t));
        write_wav_header(s_wav_buf, data_bytes);
        size_t wav_len = kWavHdrBytes + data_bytes;

        bool was_playing = s_was_playing_before_vad.exchange(false);
        bool free_prev = false;
        if (was_playing) {
            device_config_t cfg_p;
            app_state_get_config(&cfg_p);
            story_turn_state_t st_p;
            app_state_get_story_turn(&st_p);
            int fsec = cfg_p.preview_free_sec > 0 ? cfg_p.preview_free_sec : 30;
            int maxp = cfg_p.max_previews_per_turn >= 0 ? cfg_p.max_previews_per_turn : 3;
            free_prev = ((int)(st_p.elapsed_play_ms / 1000LL) < fsec && st_p.previews_used < maxp);
        }

        voice_capture_meta_t meta = {};
        meta.capture_ms = elapsed_ms;
        meta.speech_ms = speech_ms;
        meta.stop_reason = stop_reason;
        meta.floor_rms = floor_rms;
        meta.thr = speech_thr;
        meta.max_rms = max_rms_all;
        meta.raw_bytes = (uint32_t)(kWavHdrBytes + raw_samples * sizeof(int16_t));

        voice_turn_result_t res = {};
        int64_t post_start_us = esp_timer_get_time();
        bool posted = net_client_post_voice_turn_ex(s_wav_buf, wav_len, free_prev, &meta, &res);
        int64_t resp_us = esp_timer_get_time();
        ESP_LOGI(TAG, "turn timing: stop->post=%ldms post=%ldms wav=%uB (raw %luB) turn_id=%s",
                 (long)((post_start_us - stop_us) / 1000), (long)((resp_us - post_start_us) / 1000),
                 (unsigned)wav_len, (unsigned long)meta.raw_bytes, res.turn_id);
        if (!posted) {
            app_state_set_notice("Thỏ chưa nghe rõ, bé thử lại nhé!", 3200);
            app_state_set_mode(APP_MODE_IDLE);
        } else {
            dispatch_voice_result(res, was_playing);

            auto *m = (TurnMetrics *)heap_caps_calloc(1, sizeof(TurnMetrics), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (m) {
                utf8_copy(m->turn_id, sizeof(m->turn_id), res.turn_id);
                utf8_copy(m->stop_reason, sizeof(m->stop_reason), stop_reason);
                m->capture_ms = elapsed_ms;
                m->speech_ms = speech_ms;
                m->wav_bytes = (uint32_t)wav_len;
                m->post_ms = (uint32_t)((resp_us - post_start_us) / 1000);
                m->stop_us = stop_us;
                m->resp_us = resp_us;
                if (xTaskCreatePinnedToCoreWithCaps(turn_metrics_task, "turn_metrics", 4096, m, 2,
                                                    nullptr, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
                    heap_caps_free(m);
                }
            }

            /* "Didn't hear clearly": after Tho asks to repeat, reopen the mic once automatically
             * so the child just talks again instead of having to tap. */
            if (strcmp(res.action, "retry") == 0 && !auto_retry) {
                for (int i = 0; i < 80; i++) { /* wait (<= 8 s) for the TTS prompt to finish */
                    vTaskDelay(pdMS_TO_TICKS(100));
                    if (!audio_player_is_active() && app_state_get_mode() != APP_MODE_THINKING) break;
                }
                app_mode_t m_now = app_state_get_mode();
                if (m_now == APP_MODE_IDLE || m_now == APP_MODE_PLAYING || m_now == APP_MODE_REJECT) {
                    s_auto_retry_pending.store(true);
                    xTaskNotifyGive(s_vad_task);
                }
            }
        }

        s_busy.store(false);
    }
}

} // namespace

bool voice_vad_init(void)
{
    s_wav_buf = (uint8_t *)heap_caps_malloc(kWavBufCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_wav_buf) {
        ESP_LOGE(TAG, "failed to allocate %u KB PSRAM for WAV capture", (unsigned)(kWavBufCap / 1024));
        return false;
    }
    ESP_LOGI(TAG, "Auto-VAD ready (%u KB PSRAM WAV buffer, max %lus @ 16kHz)",
             (unsigned)(kWavBufCap / 1024), (unsigned long)kMaxSec);
    xTaskCreatePinnedToCoreWithCaps(vad_task, "voice_vad", 8192, nullptr, 5,
                                    &s_vad_task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return true;
}

void voice_vad_trigger(void)
{
    app_state_touch_activity();
    power_mgr_boost_now();
    app_mode_t mode = app_state_get_mode();
    if (mode == APP_MODE_LISTENING) {
        s_manual_stop.store(true);
        return;
    }
    if (mode == APP_MODE_THINKING || mode == APP_MODE_OTA ||
        mode == APP_MODE_TASK_ACTIVE || mode == APP_MODE_TASK_PENDING ||
        mode == APP_MODE_PARENT_HOME || mode == APP_MODE_POWER_MENU ||
        mode == APP_MODE_POWER_TRANSITION || s_busy.load()) {
        return;
    }
    if (mode == APP_MODE_IDLE || mode == APP_MODE_SLEEP || mode == APP_MODE_REJECT) {
        if (!mission_mgr_can_start_story_from_idle()) {
            return;
        }
    }
    s_was_playing_before_vad.store(mode == APP_MODE_PLAYING);
    s_next_story_req.store(false);
    s_auto_retry_pending.store(false);
    if (s_vad_task) xTaskNotifyGive(s_vad_task);
}

void voice_vad_trigger_next_story(void)
{
    voice_vad_trigger_next_story_ex(false);
}

void voice_vad_trigger_next_story_ex(bool free_preview)
{
    app_state_touch_activity();
    power_mgr_boost_now();
    app_mode_t mode = app_state_get_mode();
    if (mode == APP_MODE_THINKING || mode == APP_MODE_OTA || mode == APP_MODE_LISTENING ||
        mode == APP_MODE_TASK_ACTIVE || s_busy.load()) {
        return;
    }
    s_next_free_preview.store(free_preview);
    s_prev_story_req.store(false);
    s_next_story_req.store(true);
    if (s_vad_task) xTaskNotifyGive(s_vad_task);
}

bool voice_vad_has_prev_story(void)
{
    return s_prev_story_url[0] != '\0';
}

void voice_vad_trigger_prev_story_ex(bool free_preview)
{
    app_state_touch_activity();
    power_mgr_boost_now();
    app_mode_t mode = app_state_get_mode();
    if (mode == APP_MODE_THINKING || mode == APP_MODE_OTA || mode == APP_MODE_LISTENING ||
        mode == APP_MODE_TASK_ACTIVE || s_busy.load()) {
        return;
    }
    s_next_free_preview.store(free_preview);
    s_prev_story_req.store(s_prev_story_url[0] != '\0');
    s_next_story_req.store(true);
    if (s_vad_task) xTaskNotifyGive(s_vad_task);
}

bool voice_vad_trigger_debug_test(void)
{
    app_mode_t mode = app_state_get_mode();
    if (mode != APP_MODE_IDLE && mode != APP_MODE_SLEEP) return false;
    if (s_busy.load() || !s_vad_task) return false;
    app_state_touch_activity();
    power_mgr_boost_now();
    s_debug_test_res = {};
    s_debug_voice_test_req.store(true);
    xTaskNotifyGive(s_vad_task);
    return true;
}

void voice_vad_get_debug_test_result(voice_debug_test_result_t *out)
{
    if (!out) return;
    *out = s_debug_test_res;
}
