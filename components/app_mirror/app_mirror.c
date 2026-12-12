// SPDX-License-Identifier: Apache-2.0
#include "app_mirror.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_iris.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define MIRROR_BYTES_PER_PIXEL 2U
/* One frame is 460800 bytes for 480x480, so the shadow and the capture buffer
 * must live in PSRAM; internal RAM cannot hold either. */
#define MIRROR_PUBLISH_WAIT_MS 1000U
#define MIRROR_LOCK_WAIT_MS 100U

static const char *TAG = "app_mirror";

typedef struct {
    uint8_t *shadow;    /* latest published frame, little-endian RGB565 */
    uint8_t *capture;   /* snapshot served to the current screenshot */
    size_t frame_bytes;
    size_t stride_bytes;
    size_t pixels;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t frame_ready;
    volatile bool capture_pending;
    /* Web portal snapshot: the render task refreshes the shadow once, the
     * portal copies it out while holding the lock. */
    SemaphoreHandle_t snapshot_ready;
    volatile bool snapshot_pending;
    bool registered;
} mirror_t;

static mirror_t s_mirror;

/* Caller must hold the lock. Drops the in-flight capture. */
static void drop_capture_locked(void)
{
    uint8_t *capture = s_mirror.capture;
    s_mirror.capture = NULL;
    s_mirror.capture_pending = false;
    xSemaphoreGive(s_mirror.lock);
    heap_caps_free(capture);
}

static esp_err_t mirror_begin(const esp_iris_media_desc_t *requested,
                              esp_iris_media_desc_t *actual, uint32_t *total_size,
                              void *user_ctx)
{
    (void)requested;
    (void)user_ctx;
    if (actual == NULL || total_size == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_mirror.shadow == NULL || s_mirror.lock == NULL ||
        s_mirror.frame_ready == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_mirror.lock, pdMS_TO_TICKS(MIRROR_LOCK_WAIT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (s_mirror.capture != NULL) {
        xSemaphoreGive(s_mirror.lock);
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t *capture =
        heap_caps_malloc(s_mirror.frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (capture == NULL) {
        xSemaphoreGive(s_mirror.lock);
        return ESP_ERR_NO_MEM;
    }
    s_mirror.capture = capture;
    /* Drop a signal left behind by an earlier aborted capture. */
    xSemaphoreTake(s_mirror.frame_ready, 0);
    s_mirror.capture_pending = true;
    xSemaphoreGive(s_mirror.lock);

    /* The render loop publishes at ~30 fps, so one frame period is normally
     * enough; the timeout only fires when the loop has stopped. */
    if (xSemaphoreTake(s_mirror.frame_ready, pdMS_TO_TICKS(MIRROR_PUBLISH_WAIT_MS)) !=
        pdTRUE) {
        ESP_LOGW(TAG, "capture timed out waiting for a frame");
        if (xSemaphoreTake(s_mirror.lock, portMAX_DELAY) == pdTRUE) {
            drop_capture_locked();
        }
        return ESP_ERR_TIMEOUT;
    }

    if (xSemaphoreTake(s_mirror.lock, pdMS_TO_TICKS(MIRROR_LOCK_WAIT_MS)) != pdTRUE) {
        if (xSemaphoreTake(s_mirror.lock, portMAX_DELAY) == pdTRUE) {
            drop_capture_locked();
        }
        return ESP_ERR_TIMEOUT;
    }
    memcpy(capture, s_mirror.shadow, s_mirror.frame_bytes);
    xSemaphoreGive(s_mirror.lock);

    *actual = (esp_iris_media_desc_t){
        .x = 0,
        .y = 0,
        .width = (uint16_t)(s_mirror.stride_bytes / MIRROR_BYTES_PER_PIXEL),
        .height = (uint16_t)(s_mirror.frame_bytes / s_mirror.stride_bytes),
        .stride = (uint32_t)s_mirror.stride_bytes,
        .format = ESP_IRIS_PIXEL_FORMAT_RGB565,
        .quality = 0,
    };
    *total_size = (uint32_t)s_mirror.frame_bytes;
    ESP_LOGI(TAG, "capture %dx%d", (int)actual->width, (int)actual->height);
    return ESP_OK;
}

static esp_err_t mirror_read(uint32_t offset, uint8_t *out, size_t capacity,
                             size_t *out_size, void *user_ctx)
{
    (void)user_ctx;
    if (out == NULL || out_size == NULL || capacity == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(s_mirror.lock, pdMS_TO_TICKS(MIRROR_LOCK_WAIT_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = ESP_ERR_INVALID_STATE;
    if (s_mirror.capture != NULL && offset < s_mirror.frame_bytes) {
        size_t size = s_mirror.frame_bytes - offset;
        if (size > capacity) {
            size = capacity;
        }
        memcpy(out, s_mirror.capture + offset, size);
        *out_size = size;
        err = ESP_OK;
    }
    xSemaphoreGive(s_mirror.lock);
    return err;
}

static void mirror_end(void *user_ctx)
{
    (void)user_ctx;
    if (s_mirror.lock == NULL) {
        return;
    }
    if (xSemaphoreTake(s_mirror.lock, portMAX_DELAY) == pdTRUE) {
        drop_capture_locked();
    }
}

esp_err_t app_mirror_start(int width, int height)
{
    if (width <= 0 || height <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_mirror.registered) {
        return ESP_ERR_INVALID_STATE;
    }
    s_mirror.stride_bytes = (size_t)width * MIRROR_BYTES_PER_PIXEL;
    s_mirror.frame_bytes = s_mirror.stride_bytes * (size_t)height;
    s_mirror.pixels = (size_t)width * (size_t)height;

    s_mirror.lock = xSemaphoreCreateMutex();
    s_mirror.frame_ready = xSemaphoreCreateBinary();
    s_mirror.snapshot_ready = xSemaphoreCreateBinary();
    s_mirror.shadow =
        heap_caps_calloc(1, s_mirror.frame_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_mirror.lock == NULL || s_mirror.frame_ready == NULL ||
        s_mirror.snapshot_ready == NULL || s_mirror.shadow == NULL) {
        ESP_LOGE(TAG, "no memory for %dx%d shadow frame", width, height);
        heap_caps_free(s_mirror.shadow);
        s_mirror.shadow = NULL;
        if (s_mirror.frame_ready != NULL) {
            vSemaphoreDelete(s_mirror.frame_ready);
            s_mirror.frame_ready = NULL;
        }
        if (s_mirror.snapshot_ready != NULL) {
            vSemaphoreDelete(s_mirror.snapshot_ready);
            s_mirror.snapshot_ready = NULL;
        }
        if (s_mirror.lock != NULL) {
            vSemaphoreDelete(s_mirror.lock);
            s_mirror.lock = NULL;
        }
        return ESP_ERR_NO_MEM;
    }

    const esp_iris_screen_backend_t backend = {
        .begin = mirror_begin,
        .read = mirror_read,
        .end = mirror_end,
        .user_ctx = &s_mirror,
    };
    const esp_err_t err = esp_iris_screen_register(&backend);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "screen backend rejected (%s)", esp_err_to_name(err));
        heap_caps_free(s_mirror.shadow);
        s_mirror.shadow = NULL;
        vSemaphoreDelete(s_mirror.frame_ready);
        vSemaphoreDelete(s_mirror.snapshot_ready);
        vSemaphoreDelete(s_mirror.lock);
        s_mirror.frame_ready = NULL;
        s_mirror.snapshot_ready = NULL;
        s_mirror.lock = NULL;
        return err;
    }
    s_mirror.registered = true;
    ESP_LOGI(TAG, "screen mirror ready %dx%d RGB565", width, height);
    return ESP_OK;
}

void app_mirror_publish(const uint16_t *canvas)
{
    if (canvas == NULL || s_mirror.shadow == NULL) {
        return;
    }
    const bool for_capture = s_mirror.capture_pending;
    const bool for_snapshot = s_mirror.snapshot_pending;
    if (!for_capture && !for_snapshot) {
        return;
    }
    /* Non-blocking: if a capture holds the lock this frame is simply skipped
     * and the next one (about 33 ms later) satisfies the wait. */
    if (xSemaphoreTake(s_mirror.lock, 0) != pdTRUE) {
        return;
    }
    if (s_mirror.capture_pending || s_mirror.snapshot_pending) {
        const uint16_t *source = canvas;
        uint16_t *destination = (uint16_t *)s_mirror.shadow;
        for (size_t i = 0; i < s_mirror.pixels; ++i) {
            /* The canvas stores panel byte order (big-endian); ESP-Iris expects
             * little-endian RGB565 halfwords on the wire. */
            destination[i] = (uint16_t)((source[i] >> 8) | (source[i] << 8));
        }
        if (s_mirror.snapshot_pending) {
            s_mirror.snapshot_pending = false;
            xSemaphoreGive(s_mirror.snapshot_ready);
        }
        if (s_mirror.capture_pending) {
            s_mirror.capture_pending = false;
            xSemaphoreGive(s_mirror.frame_ready);
        }
    }
    xSemaphoreGive(s_mirror.lock);
}

bool app_mirror_snapshot(uint16_t *dst, size_t pixels)
{
    if (dst == NULL || pixels < s_mirror.pixels || s_mirror.snapshot_ready == NULL) {
        return false;
    }
    if (xSemaphoreTake(s_mirror.lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    xSemaphoreTake(s_mirror.snapshot_ready, 0); /* drop a stale signal */
    s_mirror.snapshot_pending = true;
    xSemaphoreGive(s_mirror.lock);

    if (xSemaphoreTake(s_mirror.snapshot_ready, pdMS_TO_TICKS(150)) != pdTRUE) {
        if (xSemaphoreTake(s_mirror.lock, portMAX_DELAY) == pdTRUE) {
            s_mirror.snapshot_pending = false;
            xSemaphoreGive(s_mirror.lock);
        }
        return false;
    }
    if (xSemaphoreTake(s_mirror.lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    memcpy(dst, s_mirror.shadow, s_mirror.pixels * sizeof(uint16_t));
    xSemaphoreGive(s_mirror.lock);
    return true;
}

