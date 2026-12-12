// SPDX-License-Identifier: Apache-2.0
#include "app_mic.h"

#include <math.h>
#include <string.h>

#include "bsp/audio.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static const char *TAG = "app_mic";

#define MIC_SAMPLE_RATE 8000
#define MIC_BLOCK_SAMPLES 128
#define MIC_TASK_STACK 4096
#define MIC_TASK_PRIORITY 3

/* Upstream constants (main.cpp processAudioBands). */
static const float k_goertzel_coeff[5] = {1.990369f, 1.913886f, 1.213360f, -0.382683f,
                                          -1.662939f};
static const float k_band_gain[5] = {28.0f, 24.0f, 20.0f, 18.0f, 16.0f};
#define MIC_FLOOR_INIT 0.030f
#define MIC_FLOOR_MIN 0.005f
#define MIC_FLOOR_MAX 0.080f
#define MIC_DB_INIT 32.0f
#define MIC_DB_MIN 30.0f
#define MIC_DB_MAX 96.0f

static esp_codec_dev_handle_t s_codec;
static SemaphoreHandle_t s_lock;
static app_mic_block_t s_block;
static bool s_have_block;

static float analyse_block(const int16_t *samples, app_mic_block_t *out, float *floor_level,
                           float *smoothed_db)
{
    int16_t min_v = 32767;
    int16_t max_v = -32768;
    int32_t sum_raw = 0;
    for (int i = 0; i < MIC_BLOCK_SAMPLES; ++i) {
        const int16_t val = samples[i];
        if (val < min_v) min_v = val;
        if (val > max_v) max_v = val;
        sum_raw += val;
    }

    const float dc_mean = (float)sum_raw / (float)MIC_BLOCK_SAMPLES;
    const float peak_to_peak = (float)(max_v - min_v);

    float ac_sum_sq = 0.0f;
    for (int i = 0; i < MIC_BLOCK_SAMPLES; ++i) {
        const float ac_sample = ((float)samples[i] - dc_mean) / 32768.0f;
        ac_sum_sq += ac_sample * ac_sample;
    }

    const float ac_rms = sqrtf(ac_sum_sq / (float)MIC_BLOCK_SAMPLES);
    const float p2p_ratio = peak_to_peak / 32768.0f;

    /* Adaptive noise floor: fast down, very slow up, clamped to the room range. */
    if (ac_rms < *floor_level) {
        *floor_level = *floor_level * 0.95f + ac_rms * 0.05f;
    } else {
        *floor_level = *floor_level * 0.998f + ac_rms * 0.002f;
    }
    if (*floor_level < MIC_FLOOR_MIN) *floor_level = MIC_FLOOR_MIN;
    if (*floor_level > MIC_FLOOR_MAX) *floor_level = MIC_FLOOR_MAX;

    const float net_rms = fmaxf(0.0f, ac_rms - *floor_level * 0.92f);

    float raw_db = MIC_DB_INIT;
    if (p2p_ratio > 0.35f || net_rms > 0.12f) {
        const float blast = fminf(1.0f, (p2p_ratio - 0.35f) / 0.55f + (net_rms / 0.25f));
        raw_db = 80.0f + blast * 15.0f;
    } else if (net_rms > 0.003f) {
        const float log_val = 20.0f * log10f(net_rms / 0.003f);
        raw_db = 38.0f + fminf(40.0f, log_val * 1.35f);
    } else {
        raw_db = 31.0f + (ac_rms / *floor_level) * 4.0f;
    }
    if (raw_db < MIC_DB_MIN) raw_db = MIC_DB_MIN;
    if (raw_db > MIC_DB_MAX) raw_db = MIC_DB_MAX;

    if (raw_db > *smoothed_db) {
        *smoothed_db = *smoothed_db * 0.40f + raw_db * 0.60f;
    } else {
        *smoothed_db = *smoothed_db * 0.75f + raw_db * 0.25f;
    }

    memset(out->bands, 0, sizeof(out->bands));
    if (net_rms > 0.003f) {
        float ac_buf[MIC_BLOCK_SAMPLES];
        for (int i = 0; i < MIC_BLOCK_SAMPLES; ++i) {
            ac_buf[i] = ((float)samples[i] - dc_mean) / 32768.0f;
        }
        /* The energy term that scales every band. */
        const float energy = 0.35f + (net_rms / (net_rms + 0.025f)) * 0.65f;
        for (int b = 0; b < 5; ++b) {
            const float coeff = k_goertzel_coeff[b];
            float q1 = 0.0f;
            float q2 = 0.0f;
            for (int i = 0; i < MIC_BLOCK_SAMPLES; ++i) {
                const float q0 = coeff * q1 - q2 + ac_buf[i];
                q2 = q1;
                q1 = q0;
            }
            const float p_sq = q1 * q1 + q2 * q2 - q1 * q2 * coeff;
            const float mag = sqrtf(fmaxf(0.0f, p_sq)) / (float)MIC_BLOCK_SAMPLES;
            float val = fminf(1.0f, mag * k_band_gain[b]);
            val *= energy;
            out->bands[b] = fminf(1.0f, val);
        }
    }
    if (p2p_ratio > 0.35f) {
        out->bands[4] = fminf(1.0f, out->bands[4] + (p2p_ratio - 0.35f) * 2.0f);
    }
    out->db = *smoothed_db;
    return *smoothed_db;
}

static void mic_task(void *arg)
{
    (void)arg;
    int16_t block[MIC_BLOCK_SAMPLES];
    float floor_level = MIC_FLOOR_INIT;
    float smoothed_db = MIC_DB_INIT;
    uint32_t sequence = 0;
    if (bsp_audio_codec_microphone_init() == NULL) {
        ESP_LOGW(TAG, "microphone codec unavailable");
        vTaskDelete(NULL);
        return;
    }
    s_codec = bsp_audio_codec_microphone_init();
    esp_codec_dev_sample_info_t format = {
        .bits_per_sample = 16,
        .channel = 1,
        .sample_rate = MIC_SAMPLE_RATE,
    };
    const int open_err = esp_codec_dev_open(s_codec, &format);
    if (open_err != ESP_CODEC_DEV_OK) {
        ESP_LOGW(TAG, "microphone open failed (%d)", open_err);
        s_codec = NULL;
        vTaskDelete(NULL);
        return;
    }
    esp_codec_dev_set_in_gain(s_codec, 24.0);
    ESP_LOGI(TAG, "microphone ready at %d Hz", MIC_SAMPLE_RATE);

    while (true) {
        if (esp_codec_dev_read(s_codec, block, sizeof(block)) != ESP_CODEC_DEV_OK) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        app_mic_block_t analysis;
        memset(&analysis, 0, sizeof(analysis));
        analyse_block(block, &analysis, &floor_level, &smoothed_db);
        analysis.sequence = ++sequence;

        if (s_lock != NULL && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE) {
            s_block = analysis;
            s_have_block = true;
            xSemaphoreGive(s_lock);
        }
    }
}

esp_err_t app_mic_start(void)
{
    if (s_lock != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    /* bsp_audio_init() is idempotent; the codec device is created inside the
     * capture task because it needs I2S running first. */
    const esp_err_t err = bsp_audio_init(NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "audio bus init failed (%s)", esp_err_to_name(err));
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return err;
    }
    if (xTaskCreate(mic_task, "pet_mic", MIC_TASK_STACK, NULL, MIC_TASK_PRIORITY, NULL) !=
        pdPASS) {
        vSemaphoreDelete(s_lock);
        s_lock = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

bool app_mic_latest(app_mic_block_t *out)
{
    if (out == NULL || s_lock == NULL) {
        return false;
    }
    bool have = false;
    if (xSemaphoreTake(s_lock, 0) == pdTRUE) {
        have = s_have_block;
        if (have) {
            *out = s_block;
        }
        xSemaphoreGive(s_lock);
    }
    return have;
}
