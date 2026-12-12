/* Application-owned personality storage.
 *
 * The creature ships with a default personality compiled into the firmware.
 * A PC may later push a new one over RPC; it is validated and persisted here so
 * the device keeps that personality across reboots without needing the PC.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define APP_PERSONA_VERSION 1
#define APP_PERSONA_NOTES_LEN 96

typedef struct {
    uint16_t version;
    uint16_t crc;
    uint32_t updated_at; /* seconds since boot when written, 0 = compiled default */
    int8_t primary_intent;
    float impulse_strength;
    float social_openness;
    float curiosity_bias;
    float attachment_bias;
    char notes[APP_PERSONA_NOTES_LEN];
} app_persona_t;

/* Fills `out` with the compiled-in default personality. */
void app_persona_defaults(app_persona_t *out);

/* Loads the saved personality. Returns ESP_ERR_NVS_NOT_FOUND when nothing is
 * stored, and ESP_ERR_INVALID_CRC / ESP_ERR_INVALID_VERSION when the stored copy
 * is unusable; in either case `out` already holds the defaults. */
esp_err_t app_persona_load(app_persona_t *out);

/* Validates and persists `persona`. Returns ESP_ERR_INVALID_ARG when a field is
 * out of range. Writes at most once per APP_PERSONA_MIN_INTERVAL_S. */
esp_err_t app_persona_save(const app_persona_t *persona);

/* True when `persona` differs meaningfully from `other`. */
bool app_persona_changed(const app_persona_t *a, const app_persona_t *b);

#ifdef __cplusplus
}
#endif
