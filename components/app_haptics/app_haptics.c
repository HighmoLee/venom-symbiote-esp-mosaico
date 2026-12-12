// SPDX-License-Identifier: Apache-2.0
#include "app_haptics.h"

#include <stddef.h>
#include <stdint.h>

#include "bsp/motor.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app_haptics";

typedef struct {
    uint8_t strength; /* percent, 0 = stopped */
    uint16_t duration_ms;
} haptic_segment_t;

/* Upstream "Soft Haptic Engine" timings. The upstream long pulse asks for
 * 115/255; the API here is percent, so it saturates at 100. */
static const haptic_segment_t k_haptic_tick[] = {{55, 12}};
static const haptic_segment_t k_haptic_sling[] = {{70, 18}};
static const haptic_segment_t k_haptic_splat[] = {{100, 8}, {80, 10}, {40, 10}};
static const haptic_segment_t k_haptic_jolt_double[] = {{80, 14}, {0, 18}, {65, 16}};
static const haptic_segment_t k_haptic_swallow[] = {{75, 32}};
static const haptic_segment_t k_haptic_long_pulse[] = {{100, 85}};

typedef struct {
    const haptic_segment_t *segments;
    uint8_t count;
} haptic_pattern_def_t;

static const haptic_pattern_def_t k_patterns[APP_HAPTIC_PATTERN_COUNT] = {
    [APP_HAPTIC_NONE] = {NULL, 0},
    [APP_HAPTIC_TICK] = {k_haptic_tick, 1},
    [APP_HAPTIC_SLING] = {k_haptic_sling, 1},
    [APP_HAPTIC_SPLAT] = {k_haptic_splat, 3},
    [APP_HAPTIC_JOLT_DOUBLE] = {k_haptic_jolt_double, 3},
    [APP_HAPTIC_SWALLOW] = {k_haptic_swallow, 1},
    [APP_HAPTIC_LONG_PULSE] = {k_haptic_long_pulse, 1},
};

static bool s_ready;
static app_haptic_pattern_t s_pattern = APP_HAPTIC_NONE;
static int64_t s_started_us;
static uint16_t s_total_ms;
static int s_applied_strength = -1;
/* Watchdog: if the caller stops servicing the motor (a wedged render loop), the
 * coil must not stay energised. */
static volatile int64_t s_last_service_us;

/* Releases the coil when the caller stops servicing it (for example a wedged
 * render loop). Without this the motor can be left energised forever. */
#define HAPTIC_STALL_TIMEOUT_US 500000

static void haptics_watchdog(void *arg)
{
    (void)arg;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(100));
        if (s_pattern != APP_HAPTIC_NONE &&
            (esp_timer_get_time() - s_last_service_us) > HAPTIC_STALL_TIMEOUT_US) {
            ESP_LOGW(TAG, "service stalled; releasing motor");
            s_pattern = APP_HAPTIC_NONE;
            s_applied_strength = 0;
            bsp_motor_set_strength(0);
        }
    }
}

esp_err_t app_haptics_init(void)
{
    if (s_ready) {
        return ESP_OK;
    }
    const esp_err_t err = bsp_motor_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "motor unavailable (%s)", esp_err_to_name(err));
        return err;
    }
    s_ready = true;
    s_last_service_us = esp_timer_get_time();
    if (xTaskCreate(haptics_watchdog, "pet_haptic", 2048, NULL, 2, NULL) != pdPASS) {
        ESP_LOGW(TAG, "watchdog task unavailable");
    }
    ESP_LOGI(TAG, "haptic motor ready");
    return ESP_OK;
}

void app_haptics_trigger(app_haptic_pattern_t pattern)
{
    if (!s_ready || pattern <= APP_HAPTIC_NONE || pattern >= APP_HAPTIC_PATTERN_COUNT) {
        return;
    }
    const haptic_pattern_def_t *def = &k_patterns[pattern];
    if (def->segments == NULL || def->count == 0) {
        return;
    }
    s_pattern = pattern;
    s_started_us = esp_timer_get_time();
    s_total_ms = 0;
    for (uint8_t i = 0; i < def->count; ++i) {
        s_total_ms += def->segments[i].duration_ms;
    }
    s_last_service_us = esp_timer_get_time();
    ESP_LOGI(TAG, "pattern %d", (int)pattern);
    app_haptics_service();
}
bool app_haptics_busy(void)
{
    return s_pattern != APP_HAPTIC_NONE;
}

void app_haptics_service(void)
{
    if (!s_ready) {
        return;
    }
    s_last_service_us = esp_timer_get_time();
    int strength = 0;
    if (s_pattern != APP_HAPTIC_NONE) {
        const haptic_pattern_def_t *def = &k_patterns[s_pattern];
        const int64_t elapsed_ms = (esp_timer_get_time() - s_started_us) / 1000;
        if (elapsed_ms >= (int64_t)s_total_ms) {
            s_pattern = APP_HAPTIC_NONE;
        } else {
            uint16_t cursor = 0;
            strength = def->segments[def->count - 1].strength;
            for (uint8_t i = 0; i < def->count; ++i) {
                cursor = (uint16_t)(cursor + def->segments[i].duration_ms);
                if (elapsed_ms < (int64_t)cursor) {
                    strength = def->segments[i].strength;
                    break;
                }
            }
        }
    }
    if (strength != s_applied_strength) {
        s_applied_strength = strength;
        bsp_motor_set_strength((uint8_t)strength);
    }
}
