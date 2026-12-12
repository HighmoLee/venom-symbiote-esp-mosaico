// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Large-model transport for the symbiote's consciousness requests.
 *
 * The engine schedules a request and hands over an OpenAI-compatible JSON body;
 * this component performs the HTTPS POST in its own task and reports the inner
 * JSON back. Configuration is app-owned and stored in its own NVS namespace, so
 * no key ever lives in the firmware image. Vibe Mode's shared information is
 * only a fallback source for the first boot:
 *
 *   llm_api_key   required, e.g. sk-...
 *   llm_url       optional, default https://api.deepseek.com/chat/completions
 *   llm_model     optional, default deepseek-chat
 *
 * When the key, the network or the reply is missing the engine falls back to
 * its local heuristics, exactly like upstream offline behaviour. */

typedef struct {
    char key[160];
    char url[160];
    char model[48];
} app_llm_config_t;

/* Loads the configuration and registers the transport. Non-fatal: a missing
 * key simply leaves the pet on local inner voices. */
esp_err_t app_llm_start(void);

/* Stores a new configuration (NVS + runtime) and enables the transport. */
esp_err_t app_llm_apply_config(const app_llm_config_t *config);

/* Copies the active configuration. */
void app_llm_get_config(app_llm_config_t *out);

/* True when a key is configured and Wi-Fi is up. */
bool app_llm_ready(void);

/* HTTP status of the last attempt (-100 = none yet). */
int app_llm_last_status(void);

/* Last model reply body (for diagnostics, never a credential). */
const char *app_llm_last_content(void);

/* Requests the transport has actually performed, and how many failed. */
unsigned app_llm_requests(void);
unsigned app_llm_failures(void);

/* Active model name. */
const char *app_llm_model(void);

/* One minimal request that proves whether the stored key is accepted.
 * Returns 200 when the endpoint answered, the provider's HTTP status otherwise
 * (401/403 mean the key is wrong), or a negative value when the request could
 * not be attempted (no key, no network, transport error). Blocking: call from a
 * task, not from the render loop. */
int app_llm_probe(void);

#ifdef __cplusplus
}
#endif
