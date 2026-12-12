// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* On-device debug portal.
 *
 * Serves a small phone-first web UI over any active interface (station IP when
 * the pet is online, or the fallback access point). The page shows live status,
 * the panel image, behaviour shortcuts and the large-model credentials, so the
 * device can be debugged with only a phone.
 *
 * The access point is opened on demand (AI key held for 2.5 s) and carries a
 * captive-portal DNS responder, so joining it pops the page up automatically.
 * Nothing here is required for normal play. */

/* Values the UI displays that belong to the rendering task. The application
 * registers a provider instead of this component depending on it. */
typedef struct {
    const char *state; /* creature state name */
    float fps;         /* current render rate */
    bool locked;       /* screen locked */
    int brightness;    /* percent */
} app_portal_status_t;

typedef void (*app_portal_status_fn)(app_portal_status_t *out);

void app_portal_set_status_source(app_portal_status_fn source);

/* Starts the HTTP server on the station link. The portal is reachable from any
 * device on the same Wi-Fi at http://<device-ip>/; there is no access point. */
esp_err_t app_portal_start(void);

#ifdef __cplusplus
}
#endif
