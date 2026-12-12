// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Microphone analysis, a verbatim port of the upstream processAudioBands():
 * 128 samples at 8 kHz every ~15 ms -> DC removal, RMS above an adaptive noise
 * floor, dB mapping with attack/release smoothing and a 5-band Goertzel
 * spectrum. The engine consumes these through venom_set_audio().
 *
 * Threading: app_mic_start() launches one capture task; the render task only
 * reads the published snapshot. */

/* A published analysis block. sequence increments once per analysed block. */
typedef struct {
    uint32_t sequence;
    float db;          /* smoothed_mic_db, 30..96 */
    float bands[5];    /* normalised spectrum bands, 0..1 */
} app_mic_block_t;

/* Initialise the ES8311 capture path at 8 kHz mono. Failure is not fatal: the
 * caller keeps feeding the engine zeros. */
esp_err_t app_mic_start(void);

/* Copy the latest analysed block. Returns false when no block has been
 * analysed yet (or the microphone is unavailable). */
bool app_mic_latest(app_mic_block_t *out);

#ifdef __cplusplus
}
#endif
