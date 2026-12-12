// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Screen mirroring for ESP-Iris screenshots.
 *
 * The pet renders into its own 480x480 RGB565 canvas and pushes it straight to
 * the panel, bypassing GSP, so esp_mosaico_gsp_iris cannot observe it. This
 * component registers a private ESP-Iris screen backend instead: the render
 * task publishes its last completed frame into a shadow buffer, and a capture
 * request copies that shadow out as little-endian RGB565 (the ESP-Iris wire
 * format). The canvas itself holds byte-swapped values for the panel, so the
 * publish step swaps bytes back.
 *
 * Threading: app_mirror_start() and app_mirror_publish() run on the calling
 * task (app initialization and the pet render loop). The ESP-Iris worker task
 * invokes the backend callbacks. A mutex guards the shadow/capture hand-off;
 * app_mirror_publish() is a no-op unless a capture is pending, so the frame
 * path pays one volatile read per frame. */

/* Register the backend with ESP-Iris. Call once after the canvas exists.
 * Returns ESP_ERR_INVALID_STATE when a backend is already registered and
 * ESP_ERR_NO_MEM when the shadow buffer cannot be allocated. */
esp_err_t app_mirror_start(int width, int height);

/* Publish one finished frame. Safe to call every frame; the copy only happens
 * while a screenshot request is waiting for it. */
void app_mirror_publish(const uint16_t *canvas);

/* Copy the most recent published frame (little-endian RGB565, width*height
 * pixels) into dst. Requests a fresh frame and waits up to 150 ms for the
 * render loop to supply one; returns false when no frame is available.
 * Used by the web portal to show the panel on a phone. */
bool app_mirror_snapshot(uint16_t *dst, size_t pixels);

#ifdef __cplusplus
}
#endif
