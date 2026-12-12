/* Application-owned personality storage: see app_persona.h for the contract. */
#include "app_persona.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"

static const char *TAG = "persona";

#define PERSONA_NAMESPACE "pet_persona"
#define PERSONA_KEY "persona"
#define APP_PERSONA_MIN_INTERVAL_S 60

static int64_t s_last_save_us;

/* Fletcher-16 over everything after the crc field. */
static uint16_t persona_crc(const app_persona_t *p)
{
    const uint8_t *bytes = (const uint8_t *)p;
    const size_t start = offsetof(app_persona_t, updated_at);
    uint16_t sum_a = 0;
    uint16_t sum_b = 0;
    for (size_t i = start; i < sizeof(app_persona_t); ++i) {
        sum_a = (uint16_t)((sum_a + bytes[i]) % 255);
        sum_b = (uint16_t)((sum_b + sum_a) % 255);
    }
    return (uint16_t)((sum_b << 8) | sum_a);
}

static bool persona_fields_valid(const app_persona_t *p)
{
    if (p->primary_intent < 0 || p->primary_intent > 15) {
        return false;
    }
    if (!isfinite(p->impulse_strength) || p->impulse_strength < 0.0f ||
        p->impulse_strength > 1.0f) {
        return false;
    }
    if (!isfinite(p->social_openness) || p->social_openness < 0.0f ||
        p->social_openness > 1.0f) {
        return false;
    }
    if (!isfinite(p->curiosity_bias) || p->curiosity_bias < -1.0f ||
        p->curiosity_bias > 1.0f) {
        return false;
    }
    if (!isfinite(p->attachment_bias) || p->attachment_bias < -1.0f ||
        p->attachment_bias > 1.0f) {
        return false;
    }
    return memchr(p->notes, '\0', sizeof(p->notes)) != NULL;
}

void app_persona_defaults(app_persona_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->version = APP_PERSONA_VERSION;
    out->updated_at = 0;
    out->primary_intent = 1; /* watch/observe */
    out->impulse_strength = 0.30f;
    out->social_openness = 0.35f;
    out->curiosity_bias = 0.15f;
    out->attachment_bias = 0.05f;
    /* The seed the mind-echo panel shows before the first consciousness update.
     * Keep it Chinese so the panel matches the authored inner-voice lines; the
     * canvas only renders characters covered by canvas_cjk_font.h. */
    strncpy(out->notes, "初光穿过玻璃，我醒了。", sizeof(out->notes) - 1);
    out->crc = persona_crc(out);
}

esp_err_t app_persona_load(app_persona_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    app_persona_defaults(out);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(PERSONA_NAMESPACE, NVS_READONLY, &handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NVS_NOT_FOUND; /* defaults already in place */
    }
    if (err != ESP_OK) {
        return err;
    }

    app_persona_t stored;
    size_t size = sizeof(stored);
    err = nvs_get_blob(handle, PERSONA_KEY, &stored, &size);
    nvs_close(handle);
    if (err != ESP_OK) {
        return err;
    }
    if (size != sizeof(stored) || stored.version != APP_PERSONA_VERSION) {
        ESP_LOGW(TAG, "stored persona unusable, using defaults");
        return ESP_ERR_INVALID_VERSION;
    }
    if (stored.crc != persona_crc(&stored) || !persona_fields_valid(&stored)) {
        ESP_LOGW(TAG, "stored persona corrupt, using defaults");
        return ESP_ERR_INVALID_CRC;
    }
    *out = stored;
    return ESP_OK;
}

esp_err_t app_persona_save(const app_persona_t *persona)
{
    if (!persona || !persona_fields_valid(persona)) {
        return ESP_ERR_INVALID_ARG;
    }

    const int64_t now = esp_timer_get_time();
    if (s_last_save_us != 0 &&
        (now - s_last_save_us) < (int64_t)APP_PERSONA_MIN_INTERVAL_S * 1000000) {
        return ESP_ERR_INVALID_STATE; /* throttled */
    }

    app_persona_t copy = *persona;
    copy.version = APP_PERSONA_VERSION;
    copy.updated_at = (uint32_t)(now / 1000000);
    copy.crc = persona_crc(&copy);

    nvs_handle_t handle;
    esp_err_t err = nvs_open(PERSONA_NAMESPACE, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_blob(handle, PERSONA_KEY, &copy, sizeof(copy));
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    if (err == ESP_OK) {
        s_last_save_us = now;
        ESP_LOGI(TAG, "persona saved (intent=%d)", (int)copy.primary_intent);
    }
    return err;
}

bool app_persona_changed(const app_persona_t *a, const app_persona_t *b)
{
    if (!a || !b) {
        return true;
    }
    if (a->primary_intent != b->primary_intent) {
        return true;
    }
    if (fabsf(a->impulse_strength - b->impulse_strength) > 0.01f ||
        fabsf(a->social_openness - b->social_openness) > 0.01f ||
        fabsf(a->curiosity_bias - b->curiosity_bias) > 0.01f ||
        fabsf(a->attachment_bias - b->attachment_bias) > 0.01f) {
        return true;
    }
    return strncmp(a->notes, b->notes, sizeof(a->notes)) != 0;
}
