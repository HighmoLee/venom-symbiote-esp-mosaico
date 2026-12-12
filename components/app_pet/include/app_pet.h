/* Line-art metaball pet for the 480x480 AMOLED panel. */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize the panel, the pet renderer and touch input.
 * Requires NVS and the recovery/OTA support to be started already.
 * Returns an error when the display cannot start; recovery stays usable. */
esp_err_t app_pet_start(void);

/* Live values for the debug portal. Safe to call from another task. */
float app_pet_fps(void);
bool app_pet_locked(void);
int app_pet_brightness(void);

/* True once at least one frame has been pushed to the panel. The boot guard in
 * main restarts the device when this never becomes true: a wedged initialise
 * then costs one reboot instead of a frozen pet. */
bool app_pet_first_frame_done(void);

#ifdef __cplusplus
}
#endif
