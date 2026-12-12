// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Haptic feedback on the on-board vibration motor.
 *
 * Mirrors the upstream "Soft Haptic Engine": each pattern is a short sequence
 * of motor strengths, so it is a table of (strength, duration) segments rather
 * than a blocking delay. app_haptics_service() must be called every frame; it
 * applies the segment for the current time.
 *
 * Threading: app_haptics_init() during startup, trigger/service from the render
 * task only. */

typedef enum {
    APP_HAPTIC_NONE = 0,
    APP_HAPTIC_TICK,        /* 12 ms at 55 %, key/HUD tap */
    APP_HAPTIC_SLING,       /* 18 ms at 70 %, device thrown/picked up */
    APP_HAPTIC_SPLAT,       /* 28 ms 100 % -> 40 %, body slammed into a wall */
    APP_HAPTIC_JOLT_DOUBLE, /* two pulses 80 % / 65 %, startled by a poke */
    APP_HAPTIC_SWALLOW,     /* 32 ms at 75 %, bug swallowed */
    APP_HAPTIC_LONG_PULSE,  /* 85 ms at 100 %, long press */
    APP_HAPTIC_PATTERN_COUNT,
} app_haptic_pattern_t;

/* Configure the motor. Returns ESP_ERR_NOT_SUPPORTED when the board has no
 * motor; callers keep running without feedback. */
esp_err_t app_haptics_init(void);

/* Start a pattern. A running pattern is replaced, as upstream does. */
void app_haptics_trigger(app_haptic_pattern_t pattern);

/* Advance the current pattern. Call once per frame. */
void app_haptics_service(void);

/* True while a pattern is being played. */
bool app_haptics_busy(void);

#ifdef __cplusplus
}
#endif
