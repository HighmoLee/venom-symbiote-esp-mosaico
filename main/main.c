// SPDX-License-Identifier: Apache-2.0
/* Composition root: recovery first, then the pet renderer. */
#include "app_control.h"
#include "app_llm.h"
#include "app_persona.h"
#include "app_pet.h"
#include "venom_bridge.h"

#include "esp_iris.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "iris_ota_support.h"
#include "nvs_flash.h"

static const char *TAG = "pet";

/* A wedged start must cost one reboot, not a frozen pet: the guard fires if no
 * frame reached the panel in time, and repeated failures roll back to Vibe Mode
 * through the retained boot loader. */
#define BOOT_GUARD_TIMEOUT_US (25LL * 1000 * 1000)

/* Configuration reads and the network client are optional: start them after the
 * first frame so a slow or damaged NVS page cannot block the pet. */
static void deferred_start_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    if (app_llm_start() != ESP_OK) {
        ESP_LOGW(TAG, "no llm_api_key; inner voice stays local");
    }
    vTaskDelete(NULL);
}

static void boot_guard_cb(void *arg)
{
    (void)arg;
    if (!app_pet_first_frame_done()) {
        ESP_LOGE(TAG, "boot guard: no frame rendered, restarting");
        esp_restart();
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_iris_boot_probe());

    const esp_timer_create_args_t guard_args = {
        .callback = boot_guard_cb,
        .arg = NULL,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "boot_guard",
    };
    esp_timer_handle_t guard = NULL;
    if (esp_timer_create(&guard_args, &guard) == ESP_OK) {
        esp_timer_start_once(guard, BOOT_GUARD_TIMEOUT_US);
    }

    ESP_ERROR_CHECK(nvs_flash_init());
    /* Recovery must remain reachable even when the display cannot start. */
    iris_ota_support_start();

    /* Personality survives reboots: the compiled default is used until a PC
     * pushes a new one, and a corrupt record falls back to it silently. */
    app_persona_t persona;
    const esp_err_t persona_err = app_persona_load(&persona);
    if (persona_err != ESP_OK && persona_err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "persona fallback (%s)", esp_err_to_name(persona_err));
    }
    venom_apply_persona(persona.primary_intent, persona.impulse_strength,
                        persona.social_openness, persona.curiosity_bias,
                        persona.attachment_bias, persona.notes);
    ESP_LOGI(TAG, "persona ready (intent=%d, notes=%s)", (int)persona.primary_intent,
             persona.notes);

    const esp_err_t err = app_pet_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "pet unavailable (%s); recovery remains active", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "pet ready");

    /* Debug/control surface over ESP-Iris; harmless when nothing calls it. */
    ESP_ERROR_CHECK_WITHOUT_ABORT(app_control_start());

    /* Optional subsystems last, off the boot path. */
    xTaskCreate(deferred_start_task, "pet_late", 4096, NULL, 2, NULL);
}
