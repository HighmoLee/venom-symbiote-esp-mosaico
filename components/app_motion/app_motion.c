// SPDX-License-Identifier: Apache-2.0
#include "app_motion.h"

#include <math.h>

#include "bsp/imu.h"
#include "esp_log.h"

static const char *TAG = "app_motion";

/* Verbatim port of the upstream IMU chain (venom_esp32 main.cpp, loop):
 *
 *   M5.Imu.getAccel(&raw_ax, &raw_ay, &raw_az);
 *   cur_gx = -raw_ax * 9.8f;  cur_gy = raw_ay * 9.8f;
 *   imu_lpf_x = imu_lpf_x * 0.82f + cur_gx * 0.18f;
 *   imu_lpf_y = imu_lpf_y * 0.82f + cur_gy * 0.18f;
 *   gx = |imu_lpf_x| > 0.8f ? imu_lpf_x * 0.45f : 0.0f;
 *   gy = |imu_lpf_y| > 0.8f ? imu_lpf_y * 0.45f : 0.0f;
 *   is_upside_down = imu_lpf_y < -3.5f;
 *
 * No calibration, no clamp and no resting baseline: upstream deliberately lets
 * the filter settle to zero gravity when the device lies flat ("平放桌面时
 * 自然归零，彻底消灭右下角假引力"). imu_lpf_y only starts at the 0.35 seed. */
#define MOTION_INIT_GRAVITY_Y 0.35f
#define MOTION_GRAVITY_SCALE 9.8f
#define MOTION_LPF_OLD 0.82f
#define MOTION_LPF_NEW 0.18f
#define MOTION_DEADBAND 0.8f
#define MOTION_TILT_GAIN 0.45f
#define MOTION_UPSIDE_DOWN_Y (-3.5f)

/* Upstream aligns to the landscape rotation: screen X is -accel.x and screen Y
 * is +accel.y. Confirmed on hardware: standing on the left edge reads
 * acc.x = +1.00 g and must pull the body towards that edge (negative gx). */
#define MOTION_AXIS_X_SIGN (-1.0f)
#define MOTION_AXIS_Y_SIGN (1.0f)

static bool s_ready;
static float s_lpf_x;
static float s_lpf_y = MOTION_INIT_GRAVITY_Y;
static float s_ax;
static float s_ay;
static float s_az = 1.0f;
static float s_gx;
static float s_gy;
static bool s_upside_down;
static unsigned s_reads_ok;
static unsigned s_reads_fail;
static unsigned s_read_errors_logged;

esp_err_t app_motion_start(void)
{
    if (s_ready) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = bsp_imu_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "BMI270 init failed (%s)", esp_err_to_name(err));
        return err;
    }
    const bsp_imu_config_t config = BSP_IMU_CONFIG_DEFAULT();
    err = bsp_imu_start(&config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "BMI270 start failed (%s)", esp_err_to_name(err));
        bsp_imu_deinit();
        return err;
    }
    s_ready = true;
    ESP_LOGI(TAG, "accelerometer ready");
    return ESP_OK;
}

bool app_motion_read(float *ax, float *ay, float *az)
{
    if (!s_ready) {
        return false;
    }
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    const esp_err_t err = bsp_imu_get_accel(&x, &y, &z);
    if (err != ESP_OK) {
        ++s_reads_fail;
        if (s_read_errors_logged < 3) {
            ++s_read_errors_logged;
            ESP_LOGW(TAG, "accel read failed (%s)", esp_err_to_name(err));
        }
        return false;
    }
    ++s_reads_ok;
    s_ax = x;
    s_ay = y;
    s_az = z;

    const float cur_x = MOTION_AXIS_X_SIGN * x * MOTION_GRAVITY_SCALE;
    const float cur_y = MOTION_AXIS_Y_SIGN * y * MOTION_GRAVITY_SCALE;
    s_lpf_x = s_lpf_x * MOTION_LPF_OLD + cur_x * MOTION_LPF_NEW;
    s_lpf_y = s_lpf_y * MOTION_LPF_OLD + cur_y * MOTION_LPF_NEW;

    s_gx = (fabsf(s_lpf_x) > MOTION_DEADBAND) ? s_lpf_x * MOTION_TILT_GAIN : 0.0f;
    s_gy = (fabsf(s_lpf_y) > MOTION_DEADBAND) ? s_lpf_y * MOTION_TILT_GAIN : 0.0f;
    s_upside_down = s_lpf_y < MOTION_UPSIDE_DOWN_Y;

    if (ax) *ax = s_ax;
    if (ay) *ay = s_ay;
    if (az) *az = s_az;
    return true;
}

void app_motion_gravity(float *gx, float *gy)
{
    if (gx) *gx = s_gx;
    if (gy) *gy = s_gy;
}

bool app_motion_upside_down(void)
{
    return s_upside_down;
}

void app_motion_stats(unsigned *ok, unsigned *fail)
{
    if (ok) *ok = s_reads_ok;
    if (fail) *fail = s_reads_fail;
}
