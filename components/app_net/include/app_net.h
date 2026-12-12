// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Station-mode Wi-Fi using the credentials provisioned in Vibe Mode.
 *
 * app_config_load_wifi() reads `wifi_ssid` / `wifi_password` from the shared
 * information that Vibe Mode owns. Nothing is written or cached here: the
 * component initialises the driver, connects, retries on drops and reports
 * whether a station connection is currently up. Without saved credentials the
 * driver still starts (the local portal needs it) but no connection is made. */

/* Brings the Wi-Fi driver up. Non-fatal: without credentials the device simply
 * stays offline and the portal can still open its own access point. */
esp_err_t app_net_start(void);

/* True while the station is associated. */
bool app_net_online(void);

/* True when Vibe Mode had a complete credential pair. */
bool app_net_configured(void);

/* Current station IPv4 in dotted form, or "-" when offline. */
const char *app_net_ip(void);

#ifdef __cplusplus
}
#endif
