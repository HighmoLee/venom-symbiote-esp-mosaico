/* C interface to the ported symbiote simulation (ESP-Mosaico port). */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void venom_init(void);
void venom_update(float dt, float gx, float gy, float tap, float fps);
void venom_node(int index, float *x, float *y, float *radius_x, float *radius_y);
float venom_energy(void);
const char *venom_state_name(void);
int venom_sleeping(void);
void venom_set_intent(int intent, const char *note);
/* Sensor inputs, matching what upstream main.cpp feeds the simulation:
 * accelerometer in g, microphone dBFS-ish level, audio high band, button. */
/* Applies a stored personality to the simulation's consciousness state. */
/* Draws a short-lived overlay in the top-left corner (ASCII, built-in font). */
void venom_hud(const char *text, float seconds);

/* Network address shown in the first HUD page ("" when the link is down). */
void venom_set_net_info(const char *ip);
void venom_apply_persona(int intent, float impulse, float openness, float curiosity,
                         float attachment, const char *notes);
void venom_set_sensors(float ax, float ay, float az, float mic_db, float audio_high,
                       int btn_pressed);
/* Upstream derives "upside down" from the filtered Y axis, not from the raw
 * sample, so the device supplies it here. Without a call the bridge falls back
 * to the raw-sample test (host simulator). */
void venom_set_orientation(int upside_down);
/* Microphone analysis from the app: one call per analysed 8 kHz block, with a
 * sequence number so a still-pending block is not fed twice. Upstream feeds
 * decibels and the 5 spectrum bands once per block. */
void venom_set_audio(uint32_t sequence, float mic_db, float b0, float b1, float b2, float b3,
                     float b4);
/* Original renderer HUD: 0 = off, 1 = neural core, 2 = telemetry. Upstream
 * toggles it with a short press of the B button. Returns the new mode. */
int venom_toggle_hud(void);
int venom_hud_mode(void);

/* Consciousness request transport. The app registers a sender that queues the
 * JSON payload and later reports the reply (or NULL on failure) from its own
 * task; the engine never blocks on the network. Without a sender every request
 * is answered by the local heuristics. */
typedef bool (*venom_llm_sender_t)(const char *payload);
void venom_set_llm_sender(venom_llm_sender_t sender);
void venom_llm_apply_response(const char *json_body);
/* Current inner-voice line (may be empty). */
const char *venom_llm_notes(void);
/* Debug one-liners for the on-device web console (static buffers owned by the bridge):
 *   venom_student_summary() -> latest student-net output "emotion / desire / behavior"
 *   venom_screen_summary()  -> crack / breach / glitch / tendril counters */
const char *venom_student_summary(void);
const char *venom_screen_summary(void);
/* Model name used in the request body (default deepseek-chat). */
void venom_llm_set_model(const char *model);
void venom_demo(const char *action);
void venom_spawn_bug(void);
/* One-shot effects since the previous call. Cleared by the call itself. */
#define VENOM_EVENT_IMPACT (1u << 0)
#define VENOM_EVENT_SWALLOW (1u << 1)
#define VENOM_EVENT_SLING (1u << 2)
#define VENOM_EVENT_DIZZY (1u << 3)
#define VENOM_EVENT_TAP (1u << 4)
#define VENOM_EVENT_NOTE (1u << 5)
unsigned venom_take_events(void);
int venom_hunt(int action);
void venom_hunt_info(int *action, int *phase);
void venom_set_hold(int enabled);

/* Queues a control action for the render task, which owns the simulation state.
 * Accepts the same strings the debug portal uses ("demo:crawl", "bug",
 * "hunt:0", "hud", "echo:text"). Safe to call from any task. */
void venom_post_action(const char *action);
/* Render profiling switch (prints a per-section summary every 120 frames). */
void venom_set_profile(int on);
/* Next background theme, matching upstream's serial "theme" command. */
void venom_next_theme(void);
int venom_bug_count(void);

/* Touch-panel poke: `count` is 1, 2 or 3+ taps at (x, y) in panel pixels. The
 * creature looks at the finger and runs the matching upstream tap reaction. */
void venom_tap_at(int x, int y, int count);

/* Debug: describes the `index`-th active bug (0 = first). type: 0 firefly,
 * 1 spider, 2 crawler, 3 flyer; state: 0 free, 1 snared, 2 caught, 3 dead.
 * Returns 0 when there is no such bug. */
int venom_bug_info(int index, int *type, int *state, float *x, float *y);

/* Original-resolution canvas the upstream Renderer composes into. */
uint16_t *venom_canvas_buffer(void);
int venom_canvas_width(void);
int venom_canvas_height(void);

#ifdef __cplusplus
}
#endif