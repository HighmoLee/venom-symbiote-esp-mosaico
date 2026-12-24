// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Iris RPC control surface for the pet.
 *
 * service 0x2010 / method 1 takes an ASCII action and answers with a short
 * ASCII result:
 *
 *   demo:crawl | demo:creep | demo:swing | demo:ball_play | demo:peek | demo:sleep
 *   bug                     spawn a prey bug
 *   hunt:0|1|2              tongue / tentacle / mucus
 *   hud                     cycle the renderer HUD
 *   echo:<text>             inject an inner-voice line
 *   portal:on|off           open or close the debug access point
 *   status                  one-line state summary
 *   impact | crack | repair 126445d debug: BtnA strike / glass crack / repair glass
 *   student | screen        126445d debug: student-net verdict / screen damage
 *
 * Simulation actions are queued for the render task (single writer); the portal
 * commands are safe from the RPC task. */

esp_err_t app_control_start(void);

#ifdef __cplusplus
}
#endif
