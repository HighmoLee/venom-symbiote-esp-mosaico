// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Accelerometer input for the simulation, ported verbatim from the upstream
 * loop: raw accelerometer -> 0.82/0.18 low pass -> 0.8 dead band -> 0.45 gain
 * -> screen-space gravity, plus the upside-down test on the filtered Y value.
 *
 * Threading: app_motion_start() during startup; app_motion_read() and the
 * getters from the render task only. */

/* Initialise the BMI270 and start it at the default rate. Failure is not fatal
 * for the caller: the pet keeps the previous fixed gravity. */
esp_err_t app_motion_start(void);

/* Read the accelerometer and advance the filter. Values are in g, exactly what
 * venom_set_sensors() expects (upstream feeds the same raw sample). */
bool app_motion_read(float *ax, float *ay, float *az);

/* Screen-space gravity for venom_update(). Both components are zero while the
 * device lies still, as upstream intends. */
void app_motion_gravity(float *gx, float *gy);

/* Upstream "is_upside_down": filtered Y below -3.5 (m/s^2 scale). */
bool app_motion_upside_down(void);

/* Bus statistics: successful and failed samples since start. */
void app_motion_stats(unsigned *ok, unsigned *fail);

#ifdef __cplusplus
}
#endif
