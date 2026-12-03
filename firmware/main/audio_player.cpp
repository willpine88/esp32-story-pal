/* SPDX-License-Identifier: Apache-2.0
 * HTTP Range MP3 Streamer & Player on Core 1 with 512 KB PSRAM ring buffer and dr_mp3. */
#include "audio_player.h"

#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_state.h"
#include "audio_hw.h"
#include "dr_mp3.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mission_mgr.h"
#include "net_client.h"
#include "power_mgr.h"

static const char *TAG = "audio_player";

namespace {

constexpr size_t kRingSize = 512 * 1024; /* 512 KB PSRAM ring buffer */
constexpr size_t kRangeChunk = 32 * 1024;
constexpr size_t kDecodeFrames = 576;    /* 1 MPEG-2/24kHz granule */

struct RingBuffer {
    uint8_t *buf = nullptr;
    size_t cap = kRingSize;
    size_t head = 0;
    size_t tail = 0;
    size_t count = 0;
    size_t total_file_bytes = 0;
    size_t bytes_consumed = 0;
    bool eof = false;
    bool error = false;
    SemaphoreHandle_t lock = nullptr;

    void reset()
    {
        xSemaphoreTake(lock, portMAX_DELAY);
        head = tail = count = 0;
        total_file_bytes = 0;
        bytes_consumed = 0;
        eof = false;
        error = false;
        xSemaphoreGive(lock);
    }

    size_t free_space_locked() const { return cap - count; }

    size_t push(const uint8_t *src, size_t n)
    {
        xSemaphoreTake(lock, portMAX_DELAY);
        size_t avail = free_space_locked();
        size_t take = n < avail ? n : avail;
        size_t first = cap - head;
        if (first > take) first = take;
        if (first > 0) memcpy(buf + head, src, first);
        if (take > first) memcpy(buf, src + first, take - first);
        head = (head + take) % cap;
        count += take;
        xSemaphoreGive(lock);
        return take;
    }

    size_t pop(uint8_t *dst, size_t n)
    {
        xSemaphoreTake(lock, portMAX_DELAY);
        size_t take = n < count ? n : count;
        size_t first = cap - tail;
        if (first > take) first = take;
        if (first > 0) memcpy(dst, buf + tail, first);
        if (take > first) memcpy(dst + first, buf, take - first);
        tail = (tail + take) % cap;
        count -= take;
        bytes_consumed += take;
        xSemaphoreGive(lock);
        return take;
    }

    size_t available()
    {
        xSemaphoreTake(lock, portMAX_DELAY);
        size_t c = count;
        xSemaphoreGive(lock);
        return c;
    }
};

struct PlayJob {
    char tts_url[128];
    char story_id[48];
    char story_url[128];
    char story_title[160];
    bool is_reject;
    bool pending;
};

RingBuffer s_ring;
SemaphoreHandle_t s_job_lock = nullptr;
TaskHandle_t s_player_task = nullptr;
TaskHandle_t s_fetch_task = nullptr;
PlayJob s_job = {};
char s_fetch_url[256] = {};

std::atomic<bool> s_stop_req{false};
std::atomic<bool> s_paused{false};
std::atomic<bool> s_active{false};
std::atomic<bool> s_job_pending{false};
std::atomic<bool> s_fetch_running{false};
std::atomic<bool> s_track_is_story{false};
/* esp_timer us of the first PCM written for the current play_sequence (0 = none yet). */
std::atomic<int64_t> s_first_audio_us{0};
char s_last_play_err[32] = {};

void record_play_error(const char *reason)
{
    if (!reason || !reason[0]) return;
    utf8_copy(s_last_play_err, sizeof(s_last_play_err), reason);
    ESP_LOGE(TAG, "play_error: %s (url=%s, free_int=%uKB)",
             reason, s_fetch_url,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024));
    if (net_client_is_wifi_ready()) {
        net_client_post_power_event("play_error", "awake", reason, 0, 0);
    }
}

/* Parse total size from Content-Range: bytes start-end/total */
size_t parse_content_range_total(const char *hdr)
{
    if (!hdr) return 0;
    const char *slash = strchr(hdr, '/');
    if (!slash || !slash[1]) return 0;
    long total = strtol(slash + 1, nullptr, 10);
    return total > 0 ? (size_t)total : 0;
}

struct RangeFetchCtx {
    size_t total_size;
    size_t chunk_got;
};

esp_err_t range_http_event_cb(esp_http_client_event_t *evt)
{
    auto *ctx = (RangeFetchCtx *)evt->user_data;
    if (!ctx) return ESP_OK;
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value) {
        if (strcasecmp(evt->header_key, "Content-Range") == 0) {
            size_t t = parse_content_range_total(evt->header_value);
            if (t > 0) ctx->total_size = t;
        } else if (strcasecmp(evt->header_key, "Content-Length") == 0 && ctx->total_size == 0) {
            long cl = strtol(evt->header_value, nullptr, 10);
            if (cl > 0) ctx->total_size = (size_t)cl;
        }
    }
    return ESP_OK;
}

void fetch_worker_task(void *)
{
    auto *net_buf = (uint8_t *)heap_caps_malloc(4096, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!net_buf) {
        record_play_error("fetch_buf_oom");
        xSemaphoreTake(s_ring.lock, portMAX_DELAY);
        s_ring.error = true;
        s_ring.eof = true;
        xSemaphoreGive(s_ring.lock);
        s_fetch_running.store(false);
        vTaskDeleteWithCaps(nullptr);
        return;
    }

    size_t offset = 0;
    size_t total_size = 0;
    int retries = 0;

    while (!s_stop_req.load()) {
        /* Wait while ring buffer is nearly full (> 448 KB buffered). */
        while (!s_stop_req.load() && s_ring.available() > (kRingSize - kRangeChunk - 8192)) {
            vTaskDelay(pdMS_TO_TICKS(25));
        }
        if (s_stop_req.load()) break;

        RangeFetchCtx ctx = {total_size, 0};
        esp_http_client_config_t cfg = {};
        cfg.url = s_fetch_url;
        cfg.method = HTTP_METHOD_GET;
        cfg.timeout_ms = 12000;
        cfg.event_handler = range_http_event_cb;
        cfg.user_data = &ctx;
        cfg.buffer_size = 4096;

        esp_http_client_handle_t client = esp_http_client_init(&cfg);
        if (!client) {
            retries++;
            if (retries > 3) break;
            vTaskDelay(pdMS_TO_TICKS(250));
            continue;
        }

        char range_hdr[64];
        size_t req_end = offset + kRangeChunk - 1;
        if (total_size > 0 && req_end >= total_size) req_end = total_size - 1;
        snprintf(range_hdr, sizeof(range_hdr), "bytes=%u-%u", (unsigned)offset, (unsigned)req_end);
        esp_http_client_set_header(client, "Range", range_hdr);

        esp_err_t err = esp_http_client_open(client, 0);
        if (err != ESP_OK) {
            esp_http_client_cleanup(client);
            retries++;
            ESP_LOGW(TAG, "Range open err=%s retry=%d url=%s", esp_err_to_name(err), retries, s_fetch_url);
            if (retries > 4) {
                char rbuf[32];
                snprintf(rbuf, sizeof(rbuf), "http_open_%s", esp_err_to_name(err));
                record_play_error(rbuf);
                xSemaphoreTake(s_ring.lock, portMAX_DELAY);
                s_ring.error = true;
                xSemaphoreGive(s_ring.lock);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }

        int64_t content_len = esp_http_client_fetch_headers(client);
        int status = esp_http_client_get_status_code(client);

        if (status == 416) {
            /* Exact EOF reached */
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            break;
        }
        if (status != 206 && status != 200) {
            ESP_LOGW(TAG, "Range HTTP %d for %s", status, s_fetch_url);
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            retries++;
            if (retries > 3) {
                char rbuf[32];
                snprintf(rbuf, sizeof(rbuf), "http_status_%d", status);
                record_play_error(rbuf);
                xSemaphoreTake(s_ring.lock, portMAX_DELAY);
                s_ring.error = true;
                xSemaphoreGive(s_ring.lock);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(300));
            continue;
        }

        retries = 0;
        if (ctx.total_size > 0) {
            total_size = ctx.total_size;
            xSemaphoreTake(s_ring.lock, portMAX_DELAY);
            s_ring.total_file_bytes = total_size;
            xSemaphoreGive(s_ring.lock);
        } else if (status == 200 && content_len > 0) {
            total_size = (size_t)content_len;
            xSemaphoreTake(s_ring.lock, portMAX_DELAY);
            s_ring.total_file_bytes = total_size;
            xSemaphoreGive(s_ring.lock);
        }

        size_t chunk_read = 0;
        while (!s_stop_req.load()) {
            int r = esp_http_client_read(client, (char *)net_buf, 4096);
            if (r < 0) {
                ESP_LOGW(TAG, "Range read error at off=%u", (unsigned)offset);
                break;
            }
            if (r == 0) break;

            size_t pushed = 0;
            while (pushed < (size_t)r && !s_stop_req.load()) {
                size_t w = s_ring.push(net_buf + pushed, (size_t)r - pushed);
                pushed += w;
                if (w == 0) vTaskDelay(pdMS_TO_TICKS(10));
            }
            offset += (size_t)r;
            chunk_read += (size_t)r;
        }

        esp_http_client_close(client);
        esp_http_client_cleanup(client);

        if (status == 200) break; /* Server sent whole file in one go */
        if (total_size > 0 && offset >= total_size) break;
        if (chunk_read == 0) break;
    }

    xSemaphoreTake(s_ring.lock, portMAX_DELAY);
    s_ring.eof = true;
    xSemaphoreGive(s_ring.lock);

    heap_caps_free(net_buf);
    s_fetch_running.store(false);
    s_fetch_task = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

size_t drmp3_on_read(void *, void *pBufferOut, size_t bytesToRead)
{
    size_t got = 0;
    auto *dst = (uint8_t *)pBufferOut;
    while (got < bytesToRead && !s_stop_req.load()) {
        size_t n = s_ring.pop(dst + got, bytesToRead - got);
        got += n;
        if (got >= bytesToRead) break;

        xSemaphoreTake(s_ring.lock, portMAX_DELAY);
        bool done = s_ring.eof && s_ring.count == 0;
        xSemaphoreGive(s_ring.lock);
        if (done) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return got;
}

/* Soft-knee digital boost (+4.9 dB) for clear playback on the 1.85" speaker without clipping. */
void apply_soft_boost_pcm(const int16_t *in_pcm, int16_t *out_pcm, size_t frames, uint32_t channels)
{
    constexpr float kGain = 1.75f;
    constexpr float kKnee = 22000.0f;
    constexpr float kHead = 9800.0f; /* asymptotes cleanly near 31800 */
    for (size_t i = 0; i < frames; i++) {
        float sample = (channels == 2)
                           ? 0.5f * ((float)in_pcm[i * 2] + (float)in_pcm[i * 2 + 1])
                           : (float)in_pcm[i];
        float v = sample * kGain;
        float av = v < 0.0f ? -v : v;
        if (av > kKnee) {
            float excess = av - kKnee;
            float limited = kKnee + (kHead * excess) / (kHead + excess);
            v = v < 0.0f ? -limited : limited;
        }
        if (v > 32767.0f) v = 32767.0f;
        if (v < -32768.0f) v = -32768.0f;
        out_pcm[i] = (int16_t)v;
    }
}

bool stream_one_mp3(const char *path_or_url, bool update_progress,
                    const char *story_id = "", const char *story_title = "")
{
    if (!path_or_url || !path_or_url[0] || s_stop_req.load()) return false;

    net_client_build_url(path_or_url, s_fetch_url, sizeof(s_fetch_url));
    ESP_LOGI(TAG, "streaming MP3: %s", s_fetch_url);

    s_ring.reset();
    s_fetch_running.store(true);
    /* Allocate mp3_fetch stack in PSRAM (HTTP-only task, zero NVS/Flash writes) so internal
     * SRAM pressure can never prevent story streaming from starting! */
    if (xTaskCreatePinnedToCoreWithCaps(fetch_worker_task, "mp3_fetch", 6144, nullptr, 4,
                                        &s_fetch_task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_fetch_running.store(false);
        record_play_error("fetch_task_oom");
        return false;
    }

    /* Pre-buffer up to 16 KB (or until EOF for short TTS replies) before starting decoder. */
    int64_t wait_start = esp_timer_get_time();
    while (!s_stop_req.load()) {
        xSemaphoreTake(s_ring.lock, portMAX_DELAY);
        size_t avail = s_ring.count;
        bool eof = s_ring.eof;
        xSemaphoreGive(s_ring.lock);
        if (avail >= 16384 || (eof && avail > 0)) break;
        if (eof && avail == 0) break;
        if (esp_timer_get_time() - wait_start > 10000000LL) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    if (s_stop_req.load()) {
        while (s_fetch_running.load()) vTaskDelay(pdMS_TO_TICKS(15));
        return false;
    }

    auto *mp3 = (drmp3 *)heap_caps_calloc(1, sizeof(drmp3), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    auto *pcm_dec = (int16_t *)heap_caps_malloc(kDecodeFrames * 2 * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    auto *pcm_mono = (int16_t *)heap_caps_malloc(kDecodeFrames * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool ok = false;

    if (mp3 && pcm_dec && pcm_mono && drmp3_init(mp3, drmp3_on_read, nullptr, nullptr, nullptr, nullptr, nullptr)) {
        uint32_t sr = mp3->sampleRate ? mp3->sampleRate : 24000;
        uint32_t ch = mp3->channels ? mp3->channels : 1;
        ESP_LOGI(TAG, "dr_mp3 opened: %lu Hz, %lu ch", (unsigned long)sr, (unsigned long)ch);

        int vol = app_state_get_volume();
        if (audio_hw_acquire_speaker(sr, vol, 2000)) {
            int last_vol = vol;
            uint8_t last_pct = 0;
            float env_lvl = 0.0f;
            device_config_t cfg_cached;
            app_state_get_config(&cfg_cached);
            int64_t commit_thr_ms = (int64_t)(cfg_cached.preview_free_sec > 0 ? cfg_cached.preview_free_sec : 30) * 1000LL;
            while (!s_stop_req.load()) {
                /* Sleep timer never fires mid-story or while audio is active;
                 * it only counts once playback stops and the device is truly idle. */
                if (s_paused.load()) {
                    env_lvl = 0.0f;
                    app_state_set_speak_level(0);
                    vTaskDelay(pdMS_TO_TICKS(40));
                    continue;
                }

                int cur_vol = app_state_get_volume();
                if (cur_vol != last_vol) {
                    audio_hw_set_speaker_volume(cur_vol);
                    last_vol = cur_vol;
                }

                drmp3_uint64 frames = drmp3_read_pcm_frames_s16(mp3, kDecodeFrames, pcm_dec);
                if (frames == 0) {
                    ok = true;
                    break;
                }

                apply_soft_boost_pcm(pcm_dec, pcm_mono, (size_t)frames, ch);

                /* Real-time PCM speech amplitude for Bé Thỏ lip-flap (24ms cadence) */
                uint32_t sum_abs = 0;
                for (size_t i = 0; i < (size_t)frames; i++) {
                    int32_t v = pcm_mono[i];
                    sum_abs += (uint32_t)(v < 0 ? -v : v);
                }
                float mean_abs = (float)sum_abs / (float)frames;
                float raw_lvl = (mean_abs - 350.0f) * (100.0f / 5600.0f);
                if (raw_lvl < 0.0f) raw_lvl = 0.0f;
                if (raw_lvl > 100.0f) raw_lvl = 100.0f;
                /* Snappy attack, gentle release so syllables open/close cleanly */
                env_lvl = (raw_lvl > env_lvl)
                              ? (env_lvl * 0.25f + raw_lvl * 0.75f)
                              : (env_lvl * 0.62f + raw_lvl * 0.38f);
                app_state_set_speak_level((uint8_t)(env_lvl + 0.5f));

                audio_hw_write_pcm(pcm_mono, (size_t)frames, 1000);
                if (s_first_audio_us.load() == 0) s_first_audio_us.store(esp_timer_get_time());

                if (update_progress) {
                    int64_t chunk_ms = (int64_t)((frames * 1000ULL) / (sr > 0 ? sr : 24000));
                    if (chunk_ms > 0) {
                        app_state_add_story_play_ms(chunk_ms);
                        story_turn_state_t st;
                        app_state_get_story_turn(&st);
                        if (!st.turn_paid && st.elapsed_play_ms >= commit_thr_ms) {
                            app_state_set_story_turn_paid(true);
                            mission_mgr_commit_turn(story_id, story_title, false);
                        }
                    }

                    xSemaphoreTake(s_ring.lock, portMAX_DELAY);
                    size_t tot = s_ring.total_file_bytes;
                    size_t done = s_ring.bytes_consumed;
                    xSemaphoreGive(s_ring.lock);
                    if (tot > 0) {
                        uint8_t pct = (uint8_t)((done * 100ULL) / tot);
                        if (pct > 100) pct = 100;
                        if (pct != last_pct) {
                            app_state_set_play_progress(pct);
                            last_pct = pct;
                        }
                    }
                }
            }
            app_state_set_speak_level(0);
            audio_hw_release_speaker(!s_stop_req.load());
        } else {
            record_play_error("spk_acquire_fail");
        }
        drmp3_uninit(mp3);
    } else {
        ESP_LOGW(TAG, "drmp3_init failed for %s", s_fetch_url);
        if (!s_last_play_err[0]) record_play_error("drmp3_init_fail");
    }

    if (mp3) heap_caps_free(mp3);
    if (pcm_dec) heap_caps_free(pcm_dec);
    if (pcm_mono) heap_caps_free(pcm_mono);

    /* Ensure HTTP fetch task has exited cleanly before reusing s_ring */
    bool prev_stop = s_stop_req.load();
    s_stop_req.store(true);
    while (s_fetch_running.load()) {
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    s_stop_req.store(prev_stop);
    return ok;
}

void player_task(void *)
{
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        PlayJob job = {};
        xSemaphoreTake(s_job_lock, portMAX_DELAY);
        if (s_job.pending) {
            job = s_job;
            s_job.pending = false;
        }
        xSemaphoreGive(s_job_lock);

        if (!job.tts_url[0] && !job.story_url[0]) {
            s_job_pending.store(false);
            if (app_state_get_mode() == APP_MODE_THINKING) {
                app_state_set_mode(APP_MODE_IDLE);
            }
            continue;
        }

        s_stop_req.store(false);
        s_paused.store(false);
        s_last_play_err[0] = '\0';
        /* Hold 240 MHz + NO_LIGHT_SLEEP + WIFI_PS_NONE for the entire playback sequence. */
        power_mgr_acquire_active();
        /* Set s_active BEFORE clearing s_job_pending so audio_player_is_active()
         * never dips false between queuing and starting playback. */
        s_active.store(true);
        s_job_pending.store(false);

        /* Step 1: Play Bé Thỏ TTS reply first */
        if (job.tts_url[0] && !s_stop_req.load()) {
            s_track_is_story.store(false);
            if (job.is_reject) {
                app_state_set_mode(APP_MODE_REJECT);
            } else if (job.story_url[0]) {
                app_state_set_play_info(job.story_id, job.story_title, false, 0);
                app_state_set_mode(APP_MODE_PLAYING);
            } else {
                app_mode_t cur_m = app_state_get_mode();
                if (cur_m == APP_MODE_IDLE || cur_m == APP_MODE_SLEEP || cur_m == APP_MODE_THINKING) {
                    app_state_set_play_info("", "", false, 0);
                    app_state_set_mode(APP_MODE_PLAYING);
                }
            }
            stream_one_mp3(job.tts_url, false);
        }

        /* Step 2: Seamlessly transition to fairy-tale story MP3 */
        if (job.story_url[0] && !s_stop_req.load()) {
            s_track_is_story.store(true);
            app_state_set_play_info(job.story_id, job.story_title, false, 0);
            app_state_set_mode(APP_MODE_PLAYING);

            bool finished = stream_one_mp3(job.story_url, true, job.story_id, job.story_title);
            if (!s_stop_req.load()) {
                if (finished) {
                    app_state_set_play_progress(100);
                    story_turn_state_t st_end;
                    app_state_get_story_turn(&st_end);
                    if (st_end.elapsed_play_ms >= 15000LL) {
                        mission_mgr_complete_story(job.story_id, job.story_title);
                    }
                } else {
                    ESP_LOGW(TAG, "story stream ended early (network/decode error)");
                    app_state_set_notice("Mất kết nối truyện, thử lại nhé!", 2800);
                }
                /* Clear active flags BEFORE returning to IDLE so the idle sleep timer
                 * starts cleanly from the exact moment playback stops. */
                s_track_is_story.store(false);
                s_paused.store(false);
                s_active.store(false);
                if (app_state_get_mode() == APP_MODE_PLAYING) {
                    app_state_set_mode(APP_MODE_IDLE);
                }
            }
        } else if (!s_stop_req.load()) {
            /* TTS-only turn (reject or suggest or control) */
            if (job.is_reject) {
                /* Hold REJECT screen briefly so child/parent sees Thỏ's gentle message */
                for (int i = 0; i < 35 && !s_stop_req.load(); i++) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
            }
            s_track_is_story.store(false);
            s_paused.store(false);
            s_active.store(false);
            app_mode_t cur_m = app_state_get_mode();
            if (cur_m != APP_MODE_SLEEP && cur_m != APP_MODE_OTA &&
                cur_m != APP_MODE_NO_CARROTS && cur_m != APP_MODE_TASK_ACTIVE &&
                cur_m != APP_MODE_TASK_PENDING && cur_m != APP_MODE_TASK_RESULT &&
                cur_m != APP_MODE_PARENT_HOME) {
                app_state_set_mode(APP_MODE_IDLE);
            }
        }

        s_track_is_story.store(false);
        s_paused.store(false);
        s_active.store(false);
        power_mgr_release_active();
    }
}

} // namespace

bool audio_player_init(void)
{
    s_ring.lock = xSemaphoreCreateMutex();
    s_job_lock = xSemaphoreCreateMutex();
    s_ring.buf = (uint8_t *)heap_caps_malloc(kRingSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_ring.buf || !s_ring.lock || !s_job_lock) {
        ESP_LOGE(TAG, "failed to allocate %u KB PSRAM ring buffer", (unsigned)(kRingSize / 1024));
        return false;
    }
    ESP_LOGI(TAG, "512 KB PSRAM MP3 ring buffer allocated cleanly (Core 1 player)");
    xTaskCreatePinnedToCoreWithCaps(player_task, "mp3_player", 8192, nullptr, 5,
                                    &s_player_task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return true;
}

void audio_player_play_sequence(const char *tts_url,
                                const char *story_id,
                                const char *story_url,
                                const char *story_title,
                                bool is_reject_reply)
{
    audio_player_stop_sync();
    app_state_touch_activity();
    power_mgr_boost_now();
    s_first_audio_us.store(0);

    xSemaphoreTake(s_job_lock, portMAX_DELAY);
    memset(&s_job, 0, sizeof(s_job));
    if (tts_url) utf8_copy(s_job.tts_url, sizeof(s_job.tts_url), tts_url);
    if (story_id) utf8_copy(s_job.story_id, sizeof(s_job.story_id), story_id);
    if (story_url) utf8_copy(s_job.story_url, sizeof(s_job.story_url), story_url);
    if (story_title) utf8_copy(s_job.story_title, sizeof(s_job.story_title), story_title);
    s_job.is_reject = is_reject_reply;
    s_job.pending = true;
    s_job_pending.store(true);
    xSemaphoreGive(s_job_lock);

    if (s_player_task) xTaskNotifyGive(s_player_task);
}

void audio_player_stop_async(void)
{
    if (s_job_lock) {
        xSemaphoreTake(s_job_lock, portMAX_DELAY);
        s_job.pending = false;
        xSemaphoreGive(s_job_lock);
    }
    s_job_pending.store(false);
    s_stop_req.store(true);
    s_paused.store(false);
    app_state_set_play_paused(false);
    app_state_set_speak_level(0);
}

void audio_player_stop_sync(void)
{
    if (s_job_lock) {
        xSemaphoreTake(s_job_lock, portMAX_DELAY);
        s_job.pending = false;
        xSemaphoreGive(s_job_lock);
    }
    s_job_pending.store(false);
    s_stop_req.store(true);
    s_paused.store(false);
    int waited_ms = 0;
    while (s_active.load() && waited_ms < 4000) {
        vTaskDelay(pdMS_TO_TICKS(20));
        waited_ms += 20;
    }
    app_state_set_play_paused(false);
}

void audio_player_pause(void)
{
    if (!s_active.load()) return;
    app_state_touch_activity();
    s_paused.store(true);
    app_state_set_play_paused(true);
}

void audio_player_resume(void)
{
    if (!s_active.load()) return;
    app_state_touch_activity();
    s_paused.store(false);
    app_state_set_play_paused(false);
}

void audio_player_toggle_pause(void)
{
    if (s_paused.load()) audio_player_resume();
    else audio_player_pause();
}

void audio_player_adjust_volume(int delta)
{
    app_state_touch_activity();
    int cur = app_state_get_volume();
    app_state_set_volume(cur + delta);
    int updated = app_state_get_volume();
    char msg[48];
    snprintf(msg, sizeof(msg), "Âm lượng: %d%%", updated);
    app_state_set_notice(msg, 2000);
}

int64_t audio_player_first_audio_us(void)
{
    return s_first_audio_us.load();
}

void audio_player_get_last_error(char *buf, size_t cap)
{
    if (!buf || cap == 0) return;
    utf8_copy(buf, cap, s_last_play_err);
}

bool audio_player_is_active(void)
{
    return s_active.load() || s_job_pending.load();
}
