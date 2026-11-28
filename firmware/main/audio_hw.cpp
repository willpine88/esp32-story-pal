/* SPDX-License-Identifier: Apache-2.0
 * Safe I2S1 bus arbiter wrapping Waveshare bsp_extra for ES8311 DAC & ES7210 ADC. */
#include "audio_hw.h"

#include <math.h>
#include "bsp/esp-bsp.h"
#include "bsp_board_extra.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "audio_hw";

namespace {

SemaphoreHandle_t s_i2s_mutex = nullptr;
bool s_codec_ready = false;

int clamp_vol(int v)
{
    if (v < 0) return 0;
    if (v > 100) return 100;
    return v;
}

} // namespace

bool audio_hw_init(void)
{
    if (!s_i2s_mutex) {
        s_i2s_mutex = xSemaphoreCreateMutex();
    }
    if (!s_i2s_mutex) return false;

    xSemaphoreTake(s_i2s_mutex, portMAX_DELAY);
    if (!s_codec_ready) {
        esp_err_t err = bsp_extra_codec_init();
        s_codec_ready = (err == ESP_OK);
        if (s_codec_ready) {
            ESP_LOGI(TAG, "ES8311 + ES7210 codec initialized on shared I2S1");
        } else {
            ESP_LOGE(TAG, "bsp_extra_codec_init failed: %s", esp_err_to_name(err));
        }
    }
    bool ok = s_codec_ready;
    xSemaphoreGive(s_i2s_mutex);
    return ok;
}

bool audio_hw_acquire_speaker(uint32_t sample_rate, int volume_pct, uint32_t timeout_ms)
{
    if (!s_codec_ready && !audio_hw_init()) return false;
    if (xSemaphoreTake(s_i2s_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        ESP_LOGW(TAG, "speaker acquire timed out waiting for I2S1 mutex");
        return false;
    }
    if (!bsp_extra_audio_acquire(BSP_EXTRA_AUDIO_OWNER_MUSIC, timeout_ms)) {
        ESP_LOGW(TAG, "bsp_extra MUSIC session busy");
        xSemaphoreGive(s_i2s_mutex);
        return false;
    }
    int applied = 0;
    esp_err_t err = bsp_extra_codec_set_fs(sample_rate, 16, I2S_SLOT_MODE_MONO);
    if (err == ESP_OK) {
        gpio_set_level(BSP_AUDIO_PA, 1);
        err = bsp_extra_codec_volume_set(clamp_vol(volume_pct), &applied);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "speaker open failed (%lu Hz): %s",
                 (unsigned long)sample_rate, esp_err_to_name(err));
        bsp_extra_audio_release();
        xSemaphoreGive(s_i2s_mutex);
        return false;
    }
    return true;
}

esp_err_t audio_hw_write_pcm(const int16_t *pcm, size_t samples, uint32_t timeout_ms)
{
    if (!pcm || samples == 0) return ESP_OK;
    size_t written = 0;
    return bsp_extra_i2s_write((void *)pcm, samples * sizeof(int16_t), &written, timeout_ms);
}

void audio_hw_set_speaker_volume(int volume_pct)
{
    int applied = 0;
    bsp_extra_codec_volume_set(clamp_vol(volume_pct), &applied);
}

void audio_hw_release_speaker(bool drain)
{
    if (drain) {
        bsp_extra_audio_drain();
    }
    bsp_extra_audio_release();
    gpio_set_level(BSP_AUDIO_PA, 0);
    xSemaphoreGive(s_i2s_mutex);
}

bool audio_hw_acquire_mic(uint32_t sample_rate, uint32_t timeout_ms)
{
    if (!s_codec_ready && !audio_hw_init()) return false;
    if (xSemaphoreTake(s_i2s_mutex, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        ESP_LOGW(TAG, "mic acquire timed out waiting for I2S1 mutex");
        return false;
    }
    /* Ensure speaker PA is completely off before opening ES7210 capture. */
    gpio_set_level(BSP_AUDIO_PA, 0);
    if (!bsp_extra_audio_acquire(BSP_EXTRA_AUDIO_OWNER_RECORDER, timeout_ms)) {
        ESP_LOGW(TAG, "bsp_extra RECORDER session busy");
        xSemaphoreGive(s_i2s_mutex);
        return false;
    }
    esp_err_t err = bsp_extra_codec_set_fs(sample_rate, 16, I2S_SLOT_MODE_MONO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "mic set_fs failed (%lu Hz): %s",
                 (unsigned long)sample_rate, esp_err_to_name(err));
        bsp_extra_audio_release();
        xSemaphoreGive(s_i2s_mutex);
        return false;
    }
    gpio_set_level(BSP_AUDIO_PA, 0);
    return true;
}

esp_err_t audio_hw_read_pcm(int16_t *pcm, size_t samples, size_t *samples_read, uint32_t timeout_ms)
{
    if (samples_read) *samples_read = 0;
    if (!pcm || samples == 0) return ESP_ERR_INVALID_ARG;
    size_t bytes_got = 0;
    esp_err_t err = bsp_extra_i2s_read(pcm, samples * sizeof(int16_t), &bytes_got, timeout_ms);
    if (samples_read) *samples_read = bytes_got / sizeof(int16_t);
    return err;
}

void audio_hw_release_mic(void)
{
    bsp_extra_audio_release();
    xSemaphoreGive(s_i2s_mutex);
}

void audio_hw_play_beep(int volume_pct)
{
    constexpr uint32_t kRate = 24000;
    constexpr size_t kSamples = (kRate * 150) / 1000; /* 150 ms gentle 2-note chime */
    auto *pcm = (int16_t *)heap_caps_malloc(kSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm) return;

    constexpr float kTwoPi = 6.28318530718f;
    for (size_t i = 0; i < kSamples; i++) {
        float t = (float)i / (float)kRate;
        float s = 0.0f;
        /* Soft rising chime: C6 (1046.5 Hz) -> E6 (1318.5 Hz) */
        if (t < 0.085f) {
            float env = fminf(1.0f, t / 0.008f) * expf(-t / 0.040f);
            s += sinf(kTwoPi * 1046.5f * t) * env;
        }
        if (t >= 0.055f) {
            float lt = t - 0.055f;
            float env = fminf(1.0f, lt / 0.008f) * expf(-lt / 0.045f);
            env *= fminf(1.0f, (0.150f - t) / 0.010f);
            s += sinf(kTwoPi * 1318.5f * lt) * env;
        }
        float out = fmaxf(-1.0f, fminf(1.0f, s * 0.35f));
        pcm[i] = (int16_t)(out * 28000.0f);
    }

    if (audio_hw_acquire_speaker(kRate, clamp_vol(volume_pct), 1500)) {
        audio_hw_write_pcm(pcm, kSamples, 1000);
        audio_hw_release_speaker(true);
    }
    heap_caps_free(pcm);
}

bool audio_hw_mic_selftest(void)
{
    constexpr uint32_t kRate = 16000;
    constexpr size_t kChunk = 320; /* 20 ms */
    int16_t buf[kChunk];

    if (!audio_hw_acquire_mic(kRate, 1500)) {
        ESP_LOGW(TAG, "Mic self-test skipped: failed to acquire mic");
        return false;
    }

    /* Discard 120 ms (6 frames) for ES7210 ADC settling */
    for (int i = 0; i < 6; i++) {
        size_t got = 0;
        audio_hw_read_pcm(buf, kChunk, &got, 200);
    }

    int frames_ok = 0;
    double mean_accum = 0.0;
    double rms_accum = 0.0;
    int32_t max_peak = 0;
    int non_zero_samples = 0;

    for (int f = 0; f < 10; f++) {
        size_t got = 0;
        if (audio_hw_read_pcm(buf, kChunk, &got, 250) != ESP_OK || got == 0) continue;
        double sum = 0.0;
        for (size_t i = 0; i < got; i++) {
            if (buf[i] != 0) non_zero_samples++;
            sum += (double)buf[i];
        }
        double mean = sum / (double)got;
        double sq = 0.0;
        for (size_t i = 0; i < got; i++) {
            double d = (double)buf[i] - mean;
            sq += d * d;
            int32_t av = (int32_t)fabs(d);
            if (av > max_peak) max_peak = av;
        }
        mean_accum += mean;
        rms_accum += sqrt(sq / (double)got);
        frames_ok++;
    }

    audio_hw_release_mic();

    if (frames_ok == 0) {
        ESP_LOGE(TAG, "Mic self-test FAILED: 0 frames read from ES7210");
        return false;
    }

    double avg_dc = mean_accum / (double)frames_ok;
    double avg_rms = rms_accum / (double)frames_ok;
    bool live = (non_zero_samples > 0 && avg_rms > 0.5);
    ESP_LOGI(TAG, "Mic self-test (16kHz, 33dB): frames=%d dc=%.1f ac_rms=%.1f peak=%ld non_zero=%d -> %s",
             frames_ok, avg_dc, avg_rms, (long)max_peak, non_zero_samples,
             live ? "LIVE_OK" : "SILENT_WARN");
    return live;
}
