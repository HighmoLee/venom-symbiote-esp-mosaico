// SPDX-License-Identifier: Apache-2.0
/* C bridge to the ported symbiote simulation.
 *
 * Follows the upstream main-loop order exactly (physiology -> relationship ->
 * expression -> symbols -> bugs -> predator -> AI -> skeleton -> voronoi ->
 * metaballs -> tentacles -> eyes -> renderer) so the original visuals and
 * behaviour run unchanged. Only the canvas backing store is ours.
 */
#include "venom_bridge.h"

#include <cmath>
#include <cstring>

#if defined(ESP_PLATFORM)
#include <nvs.h>
#endif

#include "CreatureAI.h"
#include "ExpressionLayer.h"
#include "EyeSystem.h"
#include "FluidSymbolSystem.h"
#include "LLMClient.h"
#include "MetaballSystem.h"
#include "PhysiologySystem.h"
#include "PredatorSystem.h"
#include "PreyBugSystem.h"
#include "RelationshipSystem.h"
#include "Renderer.h"
#include "RhythmDetector.h"
#include "SkeletonSystem.h"
#include "TentacleRenderer.h"
#include "VoronoiSurface.h"
#include "ImpactPhysics.h"
#include "CrackSystem.h"
#include "DisplayGlitch.h"
#include "GlassBreach.h"
#include "TendrilBreakthrough.h"
#include "BreachBehavior.h"
#include "config.h"

static SkeletonSystem s_skeleton;
static MetaballSystem s_metaballs;
static PhysiologySystem s_physiology;
static RelationshipSystem s_relationship;
static FluidSymbolSystem s_symbols;
static ExpressionLayer s_expression;
static RhythmDetector s_rhythm;
static CreatureAI s_ai;
static TentacleRenderer s_tentacles;
static PreyBugSystem s_bugs;
static PredatorSystem s_predator;
static EyeSystem s_eye;
static VoronoiSurface s_voronoi;
static Renderer s_renderer;
static ConsciousnessStateV3 s_consciousness;
static LLMClient s_llm;
/* Upstream 126445d: impact physics, glass damage and the behaviour attached. */
static ImpactPhysics s_impact_physics;
static CrackSystem s_crack_system;
static DisplayGlitch s_display_glitch;
static GlassBreach s_glass_breach;
static TendrilBreakthrough s_tendril_breakthrough;
static BreachBehavior s_breach_behavior;
/* Latest local monologue chosen by the student net (upstream main.cpp keeps
 * this between frames and feeds it into the consciousness state). */
static char s_student_notes[160];
static float s_llm_request_timer;
static bool s_llm_first_request_pulled;
/* Hand-off for an asynchronous consciousness reply: the transport task fills the
 * buffer and raises the flag, the render task consumes it. */
static char s_llm_reply_body[2048];
static volatile int s_llm_reply_state; /* 0 = none, 1 = body, 2 = failure */
/* Control actions from other tasks (portal, RPC) are queued for the render task
 * so the simulation keeps a single writer. */
static char s_pending_action[96];
static volatile int s_pending_action_ready;

static void dispatch_action(const char *action);
static void symbol_target(float &tx, float &ty);
static void trigger_impact_test(void);
static float s_hold_timer = 0.0f;
static float s_hold_delay = 0.0f;
static float s_hold_retry = 0.0f;
static float s_mismatch = 0.0f;
static CreatureState s_hold_state = STATE_IDLE;
static bool s_hold_active = false;
static bool s_hold_enabled = true;
static char s_hud_text[64];
static float s_hud_timer = 0.0f;
static float s_ax = 0.0f, s_ay = 0.0f, s_az = 1.0f;
/* -1 until the caller supplies the filtered orientation (device); the host
 * simulator keeps the raw-sample fallback. */
static int s_upside_down_override = -1;

/* One-shot effects the device turns into haptics. Latched here and cleared by
 * venom_take_events(), so a short pulse is never lost between frames. */
static unsigned s_events;
static uint32_t s_swallow_count;
static float s_mic_db = 0.0f;
static float s_audio_high = 0.0f;
static bool s_btn = false;
static bool s_prev_pressed;
/* Microphone blocks arrive from the app with a sequence number: upstream feeds
 * the engine once per analysed block, not once per rendered frame. */
static uint32_t s_audio_sequence;
static uint32_t s_audio_sequence_seen;
static float s_audio_db = 32.0f;
static float s_audio_bands[5];
static M5Canvas s_canvas;
static float s_fps = 30.0f;

/* Upstream main.cpp keeps this interaction state in the loop: a shake meter
 * that turns into a sling throw, a dizzy accumulator and the multi-tap
 * classifier. Times are in seconds since venom_init(). */
static double s_clock;
static double s_last_sling;
static double s_last_dizzy;
static double s_last_tap;
static int s_tap_counter;
static float s_dizzy_meter;
static float s_prev_ax;
static float s_prev_ay;
static float s_prev_az;
static bool s_prev_valid;

#define SLING_DYNAMIC_G 0.70f
#define SLING_COOLDOWN_S 0.350
#define DIZZY_DECAY_PER_S 0.85f
#define DIZZY_GAIN_DYNAMIC_G 0.40f
#define DIZZY_TRIGGER 3.5f
#define DIZZY_COOLDOWN_S 4.5
#define TAP_MAX_DYNAMIC_G 0.45f
#define TAP_JERK 0.14f
#define TAP_MIN_GAP_S 0.060
#define TAP_RESET_GAP_S 1.0
#define TAP_WINDOW_S 0.520

/* ---- Venom growth state persistence (upstream main.cpp "venom_state") ----
 * ESP32 only: the host simulator has no NVS. Blob layout is upstream's
 * SavedVenomState verbatim (magic "VEN2"). */
#if defined(ESP_PLATFORM)
struct SavedVenomState {
    uint32_t magic = 0x56454E32; // "VEN2"
    float phys_energy, phys_stress, phys_curiosity, phys_comfort, phys_attachment, phys_boredom;
    float drv_threat, drv_arousal, drv_curiosity, drv_comfort, drv_energy, drv_fatigue, drv_attachment, drv_habituation;
    float rel_trust, rel_resentment, rel_openness;
    float mem_gentle_ema, mem_rough_ema, mem_activity_ema;
};
static SavedVenomState s_last_saved_state;
static bool s_has_saved_state = false;
static unsigned long s_last_state_save_ms = 0;

static void loadVenomState(void)
{
    nvs_handle_t h;
    if (nvs_open("venom_state", NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    SavedVenomState s;
    size_t len = sizeof(s);
    const esp_err_t err = nvs_get_blob(h, "blob", &s, &len);
    nvs_close(h);
    if (err != ESP_OK || len != sizeof(SavedVenomState) || s.magic != 0x56454E32) {
        return;
    }
    s_physiology.setEnergy(s.phys_energy);
    s_physiology.setStress(s.phys_stress);
    s_physiology.setCuriosity(s.phys_curiosity);
    s_physiology.setComfort(s.phys_comfort);
    s_physiology.setAttachment(s.phys_attachment);
    s_physiology.setBoredom(s.phys_boredom);
    s_physiology.forceEmotionUpdate();

    DriveState &dr = s_ai.getNeuralCore().getMutableDrives();
    dr.threat      = s.drv_threat;
    dr.arousal     = s.drv_arousal;
    dr.curiosity   = s.drv_curiosity;
    dr.comfort     = s.drv_comfort;
    dr.energy      = s.drv_energy;
    dr.fatigue     = s.drv_fatigue;
    dr.attachment  = s.drv_attachment;
    dr.habituation = s.drv_habituation;

    s_relationship.restoreState(s.rel_trust, s.rel_resentment, s.rel_openness);

    VenomLongTermMemory &mem = s_ai.getMutableStudentNet().getMutableMemory();
    mem.gentle_ema   = s.mem_gentle_ema;
    mem.rough_ema    = s.mem_rough_ema;
    mem.activity_ema = s.mem_activity_ema;

    s_last_saved_state = s;
    s_has_saved_state = true;
    printf("[nvs] restored venom state: energy=%.2f attach=%.2f trust=%.2f\n",
           (double)s.phys_energy, (double)s.phys_attachment, (double)s.rel_trust);
}

static void saveVenomStateIfNeeded(void)
{
    if (millis() - s_last_state_save_ms < 90000UL) {
        return;
    }
    s_last_state_save_ms = millis();

    const DriveState &dr = s_ai.getNeuralCore().getDrives();
    SavedVenomState cur;
    cur.phys_energy     = s_physiology.getEnergy();
    cur.phys_stress     = s_physiology.getStress();
    cur.phys_curiosity  = s_physiology.getCuriosity();
    cur.phys_comfort    = s_physiology.getComfort();
    cur.phys_attachment = s_physiology.getAttachment();
    cur.phys_boredom    = s_physiology.getBoredom();
    cur.drv_threat      = dr.threat;
    cur.drv_arousal     = dr.arousal;
    cur.drv_curiosity   = dr.curiosity;
    cur.drv_comfort     = dr.comfort;
    cur.drv_energy      = dr.energy;
    cur.drv_fatigue     = dr.fatigue;
    cur.drv_attachment  = dr.attachment;
    cur.drv_habituation = dr.habituation;
    cur.rel_trust       = s_relationship.getTrust();
    cur.rel_resentment  = s_relationship.getResentment();
    cur.rel_openness    = s_relationship.getSocialOpenness();
    const VenomLongTermMemory &mem = s_ai.getStudentNet().getMemory();
    cur.mem_gentle_ema   = mem.gentle_ema;
    cur.mem_rough_ema    = mem.rough_ema;
    cur.mem_activity_ema = mem.activity_ema;

    if (s_has_saved_state) {
        const float diff = fabsf(cur.phys_energy - s_last_saved_state.phys_energy)
                         + fabsf(cur.phys_attachment - s_last_saved_state.phys_attachment)
                         + fabsf(cur.drv_attachment - s_last_saved_state.drv_attachment)
                         + fabsf(cur.drv_fatigue - s_last_saved_state.drv_fatigue)
                         + fabsf(cur.rel_trust - s_last_saved_state.rel_trust);
        if (diff < 0.02f) {
            return;
        }
    }

    nvs_handle_t h;
    if (nvs_open("venom_state", NVS_READWRITE, &h) == ESP_OK) {
        if (nvs_set_blob(h, "blob", &cur, sizeof(cur)) == ESP_OK) {
            nvs_commit(h);
            s_last_saved_state = cur;
            s_has_saved_state = true;
            printf("[nvs] saved venom state: energy=%.2f attach=%.2f trust=%.2f\n",
                   (double)cur.phys_energy, (double)cur.phys_attachment, (double)cur.rel_trust);
        }
        nvs_close(h);
    }
}
#else
static void loadVenomState(void) {}
static void saveVenomStateIfNeeded(void) {}
#endif

/* Upstream's BtnA: jolt + agitation + one ImpactPhysics strike at the upper
 * centre of the glass. This board has no second button; the debug RPC action
 * "impact" (and the host simulator's tap input) call the same helper. */
static void trigger_impact_test(void)
{
    s_ai.triggerJolt(s_skeleton, s_metaballs, 1.2f);
    s_ai.triggerAgitationStimulus(s_physiology, s_skeleton, s_tentacles);
    float cx = 0.0f;
    float cy = 0.0f;
    s_skeleton.getCenterPos(cx, cy);
    const float target_x = SCREEN_W * 0.5f;
    const float target_y = SCREEN_H * 0.30f;
    if (s_impact_physics.trigger(target_x - cx, target_y - cy, target_x, target_y, 1.4f)) {
        printf("[impact] triggered target=(%.0f,%.0f)\n", (double)target_x, (double)target_y);
    }
}

extern "C" void venom_init(void)
{
    /* Device canvas: upstream draws in 240x135; map it onto the 480x480 panel. */
    s_canvas.createSprite(480, 480);
    s_canvas.setTransform(1.0f, 0, 0);
    s_skeleton.init();
    s_metaballs.init();
    s_physiology.init();
    s_relationship.init();
    s_symbols.init();
    s_expression.init();
    s_rhythm.init();
    s_ai.init();
    s_tentacles.init();
    s_bugs.init();
    s_predator.init();
    /* Upstream also initialises these two; skipping them left the eye starting
     * at the origin and the Voronoi seeds stacked in the top-left corner. */
    s_eye.init();
    s_voronoi.init();
    s_llm.init();
    s_renderer.init(&s_canvas);
    /* Align with upstream: the default theme is THEME_DESIGN_BLUE (0x0116宝蓝).
     * The old port forced PURE_BLACK here.  "theme" action still cycles. */
    s_renderer.setTheme(THEME_DESIGN_BLUE);
    s_impact_physics.init();
    s_crack_system.init();
    s_display_glitch.init();
    s_glass_breach.init();
    s_tendril_breakthrough.init();
    s_breach_behavior.init();
    s_student_notes[0] = '\0';
    loadVenomState();
}

extern "C" void venom_update(float dt, float gx, float gy, float tap, float fps)
{
    s_fps = fps > 1.0f ? fps : 30.0f;
    const bool pressed = tap > 0.0f;

    if (s_pending_action_ready) {
        char action[sizeof(s_pending_action)];
        strncpy(action, s_pending_action, sizeof(action) - 1);
        action[sizeof(action) - 1] = '\0';
        s_pending_action_ready = 0;
        dispatch_action(action);
    }

    float head_x = 120.0f;
    float head_y = 100.0f;
    s_skeleton.getHeadPos(head_x, head_y);

    s_clock += dt;

    /* Derived the same way as upstream main.cpp. */
    const float acc_mag = std::sqrt(s_ax * s_ax + s_ay * s_ay + s_az * s_az);
    const float dynamic_g = std::max(0.0f, acc_mag - 1.0f);
    const float total_g_shake = dynamic_g;
    const bool upside_down =
        (s_upside_down_override >= 0) ? (s_upside_down_override != 0) : (s_ay < -3.5f);
    const bool btn = pressed || s_btn;

    /* Upstream feeds the microphone per analysed block: decibels, the 5 bands
     * and the beat tracker. Without a microphone the raw sensor path stands in,
     * which is what the host simulator uses. */
    if (s_audio_sequence != s_audio_sequence_seen) {
        s_audio_sequence_seen = s_audio_sequence;
        s_physiology.feedMicDecibels(s_audio_db);
        s_physiology.feedSpectrumBands(s_audio_bands[0], s_audio_bands[1], s_audio_bands[2],
                                       s_audio_bands[3], s_audio_bands[4]);
        s_rhythm.feedAudioBeat(s_audio_bands[0] * 0.70f + s_audio_bands[1] * 0.30f,
                               s_audio_bands[2], s_audio_db,
                               (unsigned long)(s_clock * 1000.0));
    } else {
        s_physiology.feedMicDecibels(s_mic_db);
    }

    /* Upstream 126445d BtnA: jolt + agitation + impact strike. The device
     * reports this input as a one-frame tap, so fire on the rising edge. */
    if (pressed && !s_prev_pressed) {
        trigger_impact_test();
    }
    s_prev_pressed = pressed;

    /* Upstream main.cpp 1.1: shake sling and the dizzy accumulator. */
    s_dizzy_meter = std::max(0.0f, s_dizzy_meter - dt * DIZZY_DECAY_PER_S);
    if (dynamic_g > DIZZY_GAIN_DYNAMIC_G) {
        s_dizzy_meter += dt * (2.0f + dynamic_g * 3.8f);
    }
    if (s_ai.getState() != STATE_SWING && s_ai.getState() != STATE_BAT_HANG) {
        if (dynamic_g > SLING_DYNAMIC_G && (s_clock - s_last_sling) > SLING_COOLDOWN_S) {
            s_last_sling = s_clock;
            s_dizzy_meter += 1.35f;
            s_tap_counter = 0;
            s_last_tap = 0.0;

            float hx = 0.0f;
            float hy = 0.0f;
            s_skeleton.getHeadPos(hx, hy);
            const SkeletonNode &head = s_skeleton.getNode(0);
            const bool on_bottom = (hy > (float)SCREEN_H - 26.0f || head.contact_bottom > 0.12f);
            const bool on_top = (hy < 26.0f || head.contact_top > 0.12f);
            const bool on_left = (hx < 26.0f || head.contact_left > 0.12f);
            const bool on_right = (hx > (float)SCREEN_W - 26.0f || head.contact_right > 0.12f);

            float dir_x = 0.0f;
            float dir_y = 0.0f;
            if (std::fabs(s_ax) > 0.20f) dir_x = (s_ax > 0.0f) ? 1.0f : -1.0f;
            if (std::fabs(s_ay) > 0.20f) dir_y = (s_ay < 0.0f) ? 1.0f : -1.0f;

            if (on_bottom) {
                dir_y = -1.0f;
                if (dir_x == 0.0f) dir_x = (hx < SCREEN_W * 0.5f) ? 0.7f : -0.7f;
            } else if (on_top) {
                dir_y = 1.0f;
                if (dir_x == 0.0f) dir_x = (hx < SCREEN_W * 0.5f) ? 0.7f : -0.7f;
            } else if (on_left) {
                dir_x = 1.0f;
                if (dir_y == 0.0f) dir_y = -0.6f;
            } else if (on_right) {
                dir_x = -1.0f;
                if (dir_y == 0.0f) dir_y = -0.6f;
            }

            const float dir_len = std::sqrt(dir_x * dir_x + dir_y * dir_y);
            if (dir_len > 0.01f) {
                dir_x /= dir_len;
                dir_y /= dir_len;
            }

            float throw_speed = 190.0f + dynamic_g * 45.0f;
            if (throw_speed > 260.0f) {
                throw_speed = 260.0f;
            }
            s_skeleton.triggerSlingThrow(dir_x, dir_y, throw_speed);
            s_tentacles.setCreepMode(false);
            s_tentacles.reset();
            s_predator.cancelHunt(&s_skeleton, &s_bugs);
            s_ai.triggerStartle(1.5f);
            s_events |= VENOM_EVENT_SLING;
        }
    }

    if (s_dizzy_meter >= DIZZY_TRIGGER && (s_clock - s_last_dizzy) > DIZZY_COOLDOWN_S) {
        s_last_dizzy = s_clock;
        s_dizzy_meter = 0.0f;
        float hx = 0.0f;
        float hy = 0.0f;
        s_skeleton.getHeadPos(hx, hy);
        const float sym_x = std::max(25.0f, std::min((float)SCREEN_W - 35.0f, hx));
        const float sym_y = std::max(28.0f, std::min((float)SCREEN_H - 25.0f, hy - 18.0f));
        s_symbols.trigger("dizzy", sym_x, sym_y, hx, hy);
        s_skeleton.triggerLocalBleb(0, 1.6f);
        s_ai.triggerStartle(1.2f);
        s_events |= VENOM_EVENT_DIZZY;
    }

    /* Upstream main.cpp 1.2: high-pass jerk tap classifier. */
    if (s_prev_valid) {
        const float d_ax = s_ax - s_prev_ax;
        const float d_ay = s_ay - s_prev_ay;
        const float d_az = s_az - s_prev_az;
        const float jerk = std::sqrt(d_ax * d_ax + d_ay * d_ay + d_az * d_az);
        if (dynamic_g < TAP_MAX_DYNAMIC_G && jerk > TAP_JERK &&
            (s_clock - s_last_tap) > TAP_MIN_GAP_S) {
            if ((s_clock - s_last_tap) > TAP_RESET_GAP_S) {
                s_tap_counter = 1;
            } else {
                ++s_tap_counter;
            }
            s_last_tap = s_clock;
            s_events |= VENOM_EVENT_TAP;
            if (s_tap_counter >= 3) {
                s_ai.handleMultiTapIrritate(s_symbols, s_expression, s_physiology, s_skeleton);
                s_tap_counter = 0;
            }
        }
        if (s_tap_counter > 0 && (s_clock - s_last_tap) > TAP_WINDOW_S) {
            if (s_tap_counter == 2) {
                s_ai.handleDoubleTap(s_symbols, s_expression, s_physiology, s_skeleton,
                                     s_tentacles);
            } else if (s_tap_counter == 1) {
                s_ai.handleSingleTap(s_symbols, s_expression, s_physiology);
            }
            s_tap_counter = 0;
        }
    }
    s_prev_ax = s_ax;
    s_prev_ay = s_ay;
    s_prev_az = s_az;
    s_prev_valid = true;

    s_physiology.update(dt, total_g_shake, upside_down, btn);
    s_relationship.update(dt, total_g_shake, s_physiology.getStress() < 0.2f);
    s_rhythm.update(dt, total_g_shake, s_physiology.getAudioHigh());

    /* Upstream schedules a consciousness request every 7 min awake / 12 min
     * asleep and then takes the state once per frame; the take clears the
     * one-shot flag so the mind echo fires for a single frame. When a transport
     * is present the first request is pulled forward to 20 s after boot so the
     * brain is observable without waiting the full interval. */
    if (!s_llm_first_request_pulled && s_llm.hasTransport()) {
        s_llm_first_request_pulled = true;
        const float interval = s_llm.intervalFor(false);
        s_llm_request_timer = interval > 20.0f ? interval - 20.0f : 0.0f;
    }
    s_llm_request_timer += dt;
    if (s_llm_request_timer >= s_llm.intervalFor(s_ai.isSleeping())) {
        s_llm_request_timer = 0.0f;
        printf("[mind] scheduling request (sleep=%d transport=%d)\n", (int)s_ai.isSleeping(),
               (int)s_llm.hasTransport());
        /* Upstream 126445d: the local student net owns behaviour/emotion; the
         * cloud hivemind only gets a short summary of the local state. */
        const VenomStudentOutput &stu_out = s_ai.getStudentNet().getLastOutput();
        char local_summary[32];
        if (stu_out.valid) {
            snprintf(local_summary, sizeof(local_summary), "%s/%s",
                     VENOM_EMOTION_NAMES[stu_out.emotion], VENOM_DESIRE_NAMES[stu_out.desire]);
        } else {
            strncpy(local_summary, s_ai.isSleeping() ? "klyntar_dream" : "calm",
                    sizeof(local_summary) - 1);
            local_summary[sizeof(local_summary) - 1] = '\0';
        }
        s_llm.requestConsciousnessUpdate(s_physiology.getEnergy(), s_physiology.getStress(),
                                         s_physiology.getCuriosity(),
                                         s_physiology.getComfort(),
                                         s_physiology.getAttachment(), s_ai.getStateName(),
                                         local_summary, s_ai.isSleeping());
    }
    s_llm.update(dt);
    if (s_llm_reply_state != 0) {
        const int state = s_llm_reply_state;
        s_llm_reply_state = 0;
        s_llm.applyTransportReply(state == 1 ? s_llm_reply_body : nullptr);
    }
    s_consciousness = s_llm.getLatestState();
    if (s_consciousness.has_new_update) {
        s_relationship.applyDeltas(s_consciousness.trust_delta,
                                   s_consciousness.resentment_delta,
                                   s_consciousness.social_openness);
    }
    /* Upstream: the student net's own monologue becomes the current notes. */
    {
        int mon_id = -1;
        const char *mon_text = nullptr;
        if (s_ai.getMutableStudentNet().consumeMonologue(mon_id, mon_text)) {
            strncpy(s_student_notes, mon_text, sizeof(s_student_notes) - 1);
            s_student_notes[sizeof(s_student_notes) - 1] = '\0';
            s_consciousness.has_new_update = true;
            printf("[student] monologue #%d: %s\n", mon_id, mon_text);
        }
        if (s_student_notes[0] != '\0') {
            strncpy(s_consciousness.notes, s_student_notes, sizeof(s_consciousness.notes) - 1);
            s_consciousness.notes[sizeof(s_consciousness.notes) - 1] = '\0';
        }
    }

    s_expression.update(dt, s_consciousness, s_physiology, s_relationship, s_rhythm, s_symbols,
                        s_skeleton, upside_down);
    s_symbols.update(dt);

    /* Upstream: ink needs to be cleared around the head, and a detected beat
     * spits out a music note symbol. Both were missing in this port. */
    s_symbols.wipePoints(head_x, head_y, 22.0f);
    if (s_rhythm.checkAndConsumeMusicNoteEvent() && !s_symbols.hasActiveSymbol() &&
        !s_ai.isSleeping()) {
        float sym_x = 0.0f;
        float sym_y = 0.0f;
        symbol_target(sym_x, sym_y);
        const char *note_type = (rand() % 2 == 0) ? "music" : "music_double";
        s_symbols.trigger(note_type, sym_x, sym_y, head_x, head_y);
        s_skeleton.triggerLocalBleb(0, 1.4f);
        s_events |= VENOM_EVENT_NOTE;
    }

    s_bugs.update(dt, head_x, head_y);
    s_predator.update(dt, s_bugs, s_skeleton, s_physiology, s_metaballs, s_ai.isSleeping());
    const uint32_t swallows = s_predator.getSwallowCount();
    if (swallows != s_swallow_count) {
        s_swallow_count = swallows;
        s_events |= VENOM_EVENT_SWALLOW;
    }
    s_ai.updateSensors(s_ax, s_ay, s_az, s_physiology, btn, &s_skeleton, &s_tentacles);
    s_ai.update(dt, s_skeleton, s_metaballs, s_tentacles, s_physiology, s_relationship,
                s_expression, s_consciousness, &s_bugs, &s_symbols);

    /* The peeking pose drags the body off-screen; it must not stay enabled
     * after the AI leaves PEEK. */
    if (!s_ai.isPeeking()) {
        s_skeleton.setPeekingMode(false);
    }

    /* ---- Upstream 126445d sections 9.1 - 9.3 --------------------------------
     * 9.1 暴躁撞击玻璃事件（小模型判定 WARNING 时由 CreatureAI 发出）
     * 9.2 撞击物理状态机
     * 9.3 接触事件驱动的裂纹 / 花屏 / 破洞 / 行为 */
    float glass_hx = 0.0f;
    float glass_hy = 0.0f;
    if (s_ai.checkAndConsumeGlassImpactEvent(glass_hx, glass_hy)) {
        s_events |= VENOM_EVENT_IMPACT; /* app_pet turns this into HAPTIC_SPLAT */
        s_metaballs.triggerSpikeBurst(8, 1.5f);
    }
    s_impact_physics.update(dt, s_skeleton, &s_metaballs);
    ImpactEvent hit_ev;
    if (s_impact_physics.checkAndConsumeContactEvent(hit_ev)) {
        s_crack_system.onImpact(hit_ev);
        s_display_glitch.trigger(hit_ev);
        s_glass_breach.onImpact(hit_ev, s_crack_system);
        s_breach_behavior.notifyImpact();
    }
    s_crack_system.update(dt);
    s_display_glitch.update(dt);
    s_glass_breach.update(dt);
    s_tendril_breakthrough.update(dt, s_skeleton, s_glass_breach, s_ai.isStartled());
    s_breach_behavior.update(dt, s_ai, s_skeleton, s_crack_system, s_glass_breach,
                             s_impact_physics, s_tendril_breakthrough);

    float crawl_x = 0.0f;
    float crawl_y = 0.0f;
    s_ai.getCrawlBias(crawl_x, crawl_y);
    float spec_bands[5];
    for (int b = 0; b < 5; ++b) {
        spec_bands[b] = s_physiology.getSmoothedSpectrumBand(b);
    }
    float dynamic_resp = s_ai.getRespiration();
    if (s_rhythm.isMusicPlaying() && !s_ai.isSleeping()) {
        dynamic_resp += std::sin(s_rhythm.getBeatPhase() * 6.28318f) * 0.12f;
    }

    s_skeleton.update(dt, gx, gy, crawl_x, crawl_y, s_physiology.getNeuroTension(),
                      s_physiology.getSpikeIntensity(), dynamic_resp, upside_down, spec_bands,
                      &s_ai.getMotorIntent(), &s_impact_physics);

    /* Impact feedback: burst spikes and droplets when the body slams a wall. */
    float imp_spd = 0.0f;
    float hit_x = 0.0f;
    float hit_y = 0.0f;
    if (s_skeleton.checkAndConsumeImpactEvent(imp_spd, hit_x, hit_y)) {
        if (s_ai.getState() != STATE_SWING && s_ai.getState() != STATE_BAT_HANG) {
            s_events |= VENOM_EVENT_IMPACT;
            s_metaballs.triggerSpikeBurst(6, 1.35f);
            for (int k = 0; k < 3; ++k) {
                const float sp_vx = ((rand() % 80) - 40) * 0.08f;
                const float sp_vy = ((rand() % 80) - 40) * 0.08f;
                s_metaballs.spawnDroplet(hit_x + sp_vx * 2.0f, hit_y + sp_vy * 2.0f, sp_vx, sp_vy,
                                         2.5f, true);
            }
        }
    }
    s_skeleton.clampToScreen();

    float look_x = head_x;
    float look_y = head_y;
    s_ai.getLookTarget(look_x, look_y);
    const bool is_stealth = (s_ai.getState() == STATE_PEEK || s_ai.getState() == STATE_CREEP);
    s_voronoi.update(dt, s_skeleton, s_physiology, look_x, look_y, s_ai.isSleeping(), is_stealth);
    s_metaballs.update(dt, s_skeleton, gx, gy, s_physiology);

    float ball_x = -1.0f;
    float ball_y = -1.0f;
    float ball_r = 0.0f;
    if (s_ai.hasActiveBall()) {
        s_ai.getBallPos(ball_x, ball_y, ball_r);
    }
    s_metaballs.computeField(s_skeleton, s_physiology, s_symbols, gx, gy, ball_x, ball_y, ball_r);
    s_tentacles.update(dt, s_skeleton, s_physiology, upside_down, s_ai.isSleeping());
    s_eye.update(dt, s_skeleton, s_physiology, look_x, look_y, s_ai.isSleeping(),
                 s_ai.isSleepPeeking());

    if (s_hold_active) {
        s_hold_timer -= dt;
        s_hold_retry -= dt;
        if (s_hold_delay > 0.0f) {
            s_hold_delay -= dt;
        } else if (s_hold_timer > 0.0f) {
            if (s_ai.getState() == s_hold_state) {
                s_mismatch = 0.0f;
            } else {
                s_mismatch += dt;
                /* Only correct a sustained departure: re-entering the state
                 * resets body pose, so doing it eagerly looks like twitching. */
                if (s_mismatch >= 2.5f && s_hold_retry <= 0.0f) {
                    float hx = 0.0f;
                    float hy = 0.0f;
                    s_skeleton.getHeadPos(hx, hy);
                    s_ai.triggerActionState(s_hold_state, &s_tentacles, &s_skeleton, hx, hy);
                    s_hold_retry = 2.5f;
                    s_mismatch = 0.0f;
                }
            }
        }
        if (s_hold_timer <= 0.0f) {
            s_hold_active = false;
        }
    }

    saveVenomStateIfNeeded();
    s_renderer.render(s_skeleton, s_metaballs, s_eye, s_tentacles, s_ai, s_physiology, s_voronoi,
                      s_symbols, s_relationship, s_expression, s_consciousness, s_fps, &s_bugs,
                      &s_predator);
    /* Upstream 126445d draw order: crack / breach / glitch overlays sit on
     * top of the renderer output and below the one-shot HUD message. */
    s_crack_system.draw(s_canvas);
    s_tendril_breakthrough.drawBackground(s_canvas);
    s_glass_breach.draw(s_canvas);
    s_tendril_breakthrough.drawForeground(s_canvas);
    s_display_glitch.apply(s_canvas);
    s_impact_physics.drawDebug(s_canvas);
    s_breach_behavior.drawDebug(s_canvas);

    if (s_hud_timer > 0.0f) {
        s_canvas.setTextColor(0xFFFF);
        s_canvas.setTextSize(2);
        /* Port: keep one-shot messages clear of the panel's rounded corners and
         * below the inset HUD panel. */
        s_canvas.drawString(s_hud_text, HUD_SAFE_INSET + 4, HUD_TOP + 52);
        s_hud_timer -= dt;
    }
}





extern "C" void venom_node(int index, float *x, float *y, float *radius_x, float *radius_y)
{
    if (index < 0 || index >= SKELETON_NODE_COUNT) {
        return;
    }
    const SkeletonNode &node = s_skeleton.getNode(index);
    if (x) {
        *x = node.x;
    }
    if (y) {
        *y = node.y;
    }
    if (radius_x) {
        *radius_x = node.radius_x;
    }
    if (radius_y) {
        *radius_y = node.radius_y;
    }
}

extern "C" float venom_energy(void)
{
    return s_physiology.getEnergy();
}

extern "C" const char *venom_state_name(void)
{
    return s_ai.getStateName();
}


/* Debug snapshots for the on-device web console. The render task owns these
 * sources; reading a few scalars from the HTTP task is fine for diagnostics. */
extern "C" const char *venom_student_summary(void)
{
    static char buf[96];
    const VenomStudentOutput &o = s_ai.getStudentNet().getLastOutput();
    if (!o.valid) {
        return "warming up";
    }
    const int emo = (int)o.emotion;
    const int des = (int)o.desire;
    const int beh = (int)o.behavior;
    snprintf(buf, sizeof(buf), "%s · %s · %s",
             (emo >= 0 && emo < (int)(sizeof(VENOM_EMOTION_NAMES) / sizeof(VENOM_EMOTION_NAMES[0])))
                 ? VENOM_EMOTION_NAMES[emo] : "?",
             (des >= 0 && des < (int)(sizeof(VENOM_DESIRE_NAMES) / sizeof(VENOM_DESIRE_NAMES[0])))
                 ? VENOM_DESIRE_NAMES[des] : "?",
             (beh >= 0 && beh < (int)(sizeof(VENOM_BEHAVIOR_NAMES) / sizeof(VENOM_BEHAVIOR_NAMES[0])))
                 ? VENOM_BEHAVIOR_NAMES[beh] : "?");
    return buf;
}

extern "C" const char *venom_screen_summary(void)
{
    static char buf[128];
    snprintf(buf, sizeof(buf), "裂纹 %u 段 · 破洞 %d · 花屏 %d · 穿屏 %d%s",
             (unsigned)s_crack_system.getSegmentCount(), s_glass_breach.getHoleCount(),
             s_display_glitch.getActiveCount(), s_tendril_breakthrough.getActiveCount(),
             s_impact_physics.isActive() ? " · 撞击中" : "");
    return buf;
}


extern "C" int venom_sleeping(void)
{
    return s_ai.isSleeping() ? 1 : 0;
}


extern "C" void venom_set_intent(int intent, const char *note)
{
    /* The consciousness state is re-read from the provider every frame, so the
     * override has to land there rather than in the frame-local copy. */
    ConsciousnessStateV3 state = s_llm.getLatestState();
    if (intent >= 0 && intent <= (int)INTENT_IDLE) {
        state.primary_intent = (V3Intent)intent;
    }
    if (note) {
        strncpy(state.notes, note, sizeof(state.notes) - 1);
        state.notes[sizeof(state.notes) - 1] = '\0';
    }
    state.has_new_update = true;
    s_llm.seedState(state);
}

extern "C" uint16_t *venom_canvas_buffer(void)
{
    return s_canvas.getBuffer();
}

extern "C" int venom_canvas_width(void)
{
    return s_canvas.width();
}

extern "C" int venom_canvas_height(void)
{
    return s_canvas.height();
}



static bool demo_state_for(const char *name, CreatureState &out)
{
    struct Entry {
        const char *name;
        CreatureState state;
    };
    static const Entry table[] = {
        {"crawl", STATE_CRAWL},       {"creep", STATE_CREEP},
        {"peek", STATE_PEEK},         {"swing", STATE_SWING},
        {"bounce", STATE_BOUNCE},     {"roll", STATE_ROLL},
        {"ball_play", STATE_BALL_PLAY}, {"catch_dust", STATE_CATCH_DUST},
        {"bat_hang", STATE_BAT_HANG}, {"sleep", STATE_SLEEP},
    };
    for (const Entry &e : table) {
        if (strcmp(name, e.name) == 0) {
            out = e.state;
            return true;
        }
    }
    return false;
}

extern "C" void venom_demo(const char *action)
{
    if (!action) {
        return;
    }
    s_ai.requestDemoAction(String(action), s_skeleton, s_tentacles, s_physiology, s_expression);

    /* Hold the requested behaviour so it can be inspected; released after 10 s. */
    CreatureState target;
    if (s_hold_enabled && demo_state_for(action, target)) {
        s_hold_state = target;
        s_hold_active = true;
        s_hold_delay = 1.0f;
        s_hold_retry = 0.0f;
        s_mismatch = 0.0f;
        s_hold_timer = 10.0f;
    }
}

extern "C" void venom_spawn_bug(void)
{
    s_bugs.spawnBugImmediate();
}

extern "C" unsigned venom_take_events(void)
{
    const unsigned events = s_events;
    s_events = 0;
    return events;
}

extern "C" int venom_hunt(int action)
{
    if (!s_bugs.hasActiveBug()) {
        s_bugs.spawnBugImmediate();
    }
    HuntAction kind = HUNT_TONGUE;
    if (action == 1) {
        kind = HUNT_TENTACLE;
    } else if (action == 2) {
        kind = HUNT_MUCUS;
    }
    s_predator.forceHunt(kind, s_bugs, s_skeleton);
    return s_predator.isHunting() ? 1 : 0;
}

extern "C" void venom_tap_at(int x, int y, int count)
{
    /* Upstream's tap classifier reacts to knocks; the panel gives us the same
     * gestures with a position, so the gaze answers the finger first. */
    if (count == 2) {
        s_ai.handleDoubleTap(s_symbols, s_expression, s_physiology, s_skeleton, s_tentacles);
    } else if (count >= 3) {
        s_ai.handleMultiTapIrritate(s_symbols, s_expression, s_physiology, s_skeleton);
    } else {
        s_ai.handleSingleTap(s_symbols, s_expression, s_physiology);
    }
    if (x >= 0 && y >= 0) {
        s_ai.lookAt((float)x, (float)y);
    }
}

extern "C" int venom_bug_info(int index, int *type, int *state, float *x, float *y)
{
    int seen = -1;
    for (int i = 0; i < PreyBugSystem::MAX_BUGS; ++i) {
        const PreyBug &bug = s_bugs.getBug(i);
        if (!bug.active || bug.state == BUG_DEAD) {
            continue;
        }
        ++seen;
        if (seen != index) {
            continue;
        }
        if (type != nullptr) {
            *type = (int)bug.type;
        }
        if (state != nullptr) {
            *state = (int)bug.state;
        }
        if (x != nullptr) {
            *x = bug.x;
        }
        if (y != nullptr) {
            *y = bug.y;
        }
        return 1;
    }
    return 0;
}

extern "C" int venom_bug_count(void)
{
    return s_bugs.getActiveBugCount();
}

extern "C" void venom_hunt_info(int *action, int *phase)
{
    if (action) {
        *action = (int)s_predator.getCurrentAction();
    }
    if (phase) {
        *phase = (int)s_predator.getCurrentPhase();
    }
}

extern "C" void venom_set_hold(int enabled)
{
    s_hold_enabled = enabled != 0;
    if (!s_hold_enabled) {
        s_hold_active = false;
    }
}

extern "C" void venom_set_sensors(float ax, float ay, float az, float mic_db, float audio_high,
                                   int btn_pressed)
{
    s_ax = ax;
    s_ay = ay;
    s_az = az;
    s_mic_db = mic_db;
    s_audio_high = audio_high;
    s_btn = btn_pressed != 0;
}

extern "C" void venom_set_orientation(int upside_down)
{
    s_upside_down_override = upside_down ? 1 : 0;
}

extern "C" void venom_set_audio(uint32_t sequence, float mic_db, float b0, float b1, float b2,
                                float b3, float b4)
{
    s_audio_sequence = sequence;
    s_audio_db = mic_db;
    s_audio_bands[0] = b0;
    s_audio_bands[1] = b1;
    s_audio_bands[2] = b2;
    s_audio_bands[3] = b3;
    s_audio_bands[4] = b4;
}

extern "C" int venom_toggle_hud(void)
{
    s_renderer.toggleHUD();
    /* Upstream 126445d: toggling the HUD also "repairs" the glass — clears the
     * cracks, holes, glitch, breakthrough tendrils and breach behaviour. */
    s_crack_system.reset();
    s_glass_breach.reset();
    s_display_glitch.reset();
    s_tendril_breakthrough.reset();
    s_breach_behavior.reset();
    return s_renderer.getHUDMode();
}

extern "C" int venom_hud_mode(void)
{
    return s_renderer.getHUDMode();
}

extern "C" void venom_set_llm_sender(venom_llm_sender_t sender)
{
    s_llm.setTransport(sender);
}

extern "C" void venom_llm_set_model(const char *model)
{
    s_llm.setModel(model);
}

extern "C" const char *venom_llm_notes(void)
{
    return s_llm.getLatestNotes();
}

extern "C" void venom_set_profile(int on)
{
    s_renderer.setProfile(on != 0);
}

extern "C" void venom_next_theme(void)
{
    s_renderer.nextTheme();
}

extern "C" void venom_post_action(const char *action)
{
    if (action == nullptr || action[0] == '\0') {
        return;
    }
    strncpy(s_pending_action, action, sizeof(s_pending_action) - 1);
    s_pending_action[sizeof(s_pending_action) - 1] = '\0';
    s_pending_action_ready = 1;
}

/* Executed on the render task at the top of venom_update(). */
/* Symbols are injected into the same scalar field as the body, so a target
 * inside the silhouette is swallowed and smeared. Pick the first direction that
 * clears the body and keeps the symbol away from the screen edges, preferring
 * "outward" and then "upward" the way the original ink puffs float. */
static void symbol_target(float &tx, float &ty)
{
    float hx = 0.0f;
    float hy = 0.0f;
    s_skeleton.getHeadPos(hx, hy);
    float cx = 0.0f;
    float cy = 0.0f;
    const int nodes = s_skeleton.getNodeCount();
    for (int i = 0; i < nodes; ++i) {
        const SkeletonNode &node = s_skeleton.getNode(i);
        cx += node.x;
        cy += node.y;
    }
    cx /= (float)nodes;
    cy /= (float)nodes;

    const SkeletonNode &head = s_skeleton.getNode(0);
    const float reach = std::max(head.radius_x, head.radius_y) + 52.0f;
    const float margin = 56.0f;

    float ox = hx - cx;
    float oy = hy - cy;
    const float len = std::sqrt(ox * ox + oy * oy);
    if (len < 1.0f) {
        ox = 0.0f;
        oy = -1.0f;
    } else {
        ox /= len;
        oy /= len;
    }

    const float dirs[4][2] = {
        {ox, oy},                                  /* away from the body      */
        {0.0f, -1.0f},                             /* up                      */
        {ox * 0.5f, -0.86f},                       /* up and outward          */
        {(hx < (float)SCREEN_W * 0.5f) ? 1.0f : -1.0f, -0.4f}, /* toward the middle */
    };

    float best_x = hx;
    float best_y = hy - reach;
    bool found = false;
    for (int i = 0; i < 4 && !found; ++i) {
        const float dx = dirs[i][0];
        const float dy = dirs[i][1];
        const float dlen = std::sqrt(dx * dx + dy * dy);
        if (dlen < 0.01f) {
            continue;
        }
        const float x = hx + (dx / dlen) * reach;
        const float y = hy + (dy / dlen) * reach;
        if (x < margin || x > (float)SCREEN_W - margin || y < margin ||
            y > (float)SCREEN_H - margin) {
            continue;
        }
        best_x = x;
        best_y = y;
        found = true;
    }
    if (!found) {
        best_x = std::max(margin, std::min((float)SCREEN_W - margin, best_x));
        best_y = std::max(margin, std::min((float)SCREEN_H - margin, best_y));
    }
    tx = best_x;
    ty = best_y;
}

static void dispatch_action(const char *action)
{
    if (strncmp(action, "demo:", 5) == 0) {
        venom_demo(action + 5);
    } else if (strncmp(action, "echo:", 5) == 0) {
        char body[320];
        body[0] = '\0';
        /* Escape the text into the same JSON shape the model reply uses. */
        size_t used = 0;
        const size_t prefix = sizeof("{\"notes\":\"") - 1;
        memcpy(body, "{\"notes\":\"", prefix);
        used = prefix;
        for (const char *c = action + 5; *c && used + 8 < sizeof(body); ++c) {
            if (*c == '"' || *c == '\\') {
                body[used++] = '\\';
                body[used++] = *c;
            } else {
                body[used++] = *c;
            }
        }
        body[used++] = '"';
        body[used++] = '}';
        body[used] = '\0';
        s_llm.applyTransportReply(body);
    } else if (strcmp(action, "bug") == 0) {
        venom_spawn_bug();
    } else if (strncmp(action, "hunt:", 5) == 0) {
        venom_hunt(atoi(action + 5));
    } else if (strcmp(action, "hud") == 0) {
        venom_toggle_hud();
    } else if (strncmp(action, "prof:", 5) == 0) {
        venom_set_profile(action[5] == '1');
        printf("[prof] %s\n", action[5] == '1' ? "on" : "off");
    } else if (strcmp(action, "theme") == 0) {
        venom_next_theme();
    } else if (strncmp(action, "symbol:", 7) == 0) {
        float hx = 0.0f;
        float hy = 0.0f;
        float tx = 0.0f;
        float ty = 0.0f;
        s_skeleton.getHeadPos(hx, hy);
        symbol_target(tx, ty);
        s_symbols.trigger(action + 7, tx, ty, hx, hy);
    } else if (strncmp(action, "poke:", 5) == 0) {
        /* Debug: "poke:<x>,<y>[,<count>]" exercises the panel's tap reaction
         * without a finger on the glass. */
        int x = 0;
        int y = 0;
        int count = 1;
        if (sscanf(action + 5, "%d,%d,%d", &x, &y, &count) >= 2) {
            venom_tap_at(x, y, count);
        }
    } else if (strcmp(action, "stim") == 0) {
        /* Upstream's "stim" injected a touch contact to exercise habituation. */
        s_ai.triggerJolt(s_skeleton, s_metaballs, 1.2f);
    } else if (strcmp(action, "impact") == 0) {
        /* Debug: upstream BtnA — jolt + agitation + ImpactPhysics strike. */
        trigger_impact_test();
    } else if (strcmp(action, "crack") == 0) {
        /* Debug: the renderer's older glass-crack effect (upstream serial "crack"). */
        float hx = 0.0f;
        float hy = 0.0f;
        s_skeleton.getHeadPos(hx, hy);
        s_renderer.triggerGlassImpact(hx, hy);
        s_metaballs.triggerSpikeBurst(8, 1.5f);
        s_events |= VENOM_EVENT_IMPACT;
    } else if (strcmp(action, "repair") == 0) {
        /* Repair the glass: the same resets as upstream's BtnB repair (crack /
         * hole / glitch / breakthrough / breach behaviour), plus the legacy
         * renderer crack layers and any in-flight impact impulse. */
        s_crack_system.reset();
        s_glass_breach.reset();
        s_display_glitch.reset();
        s_tendril_breakthrough.reset();
        s_breach_behavior.reset();
        s_impact_physics.reset();
        s_renderer.resetGlassCrack();
        printf("[repair] glass restored\n");
    } else if (strcmp(action, "mind:now") == 0) {
        /* Force the next consciousness request instead of waiting for the
         * 7-minute cadence; used when debugging the model link. The 300 s
         * throttle is bypassed too, otherwise the request is silently dropped. */
        s_llm.forceNextRequest();
        s_llm_request_timer = 1.0e9f;
        s_llm_first_request_pulled = true;
    }
}

extern "C" void venom_llm_apply_response(const char *json_body)
{
    /* Called from the transport task; the render task applies it so the state
     * machine stays single-writer. */
    if (json_body != nullptr) {
        strncpy(s_llm_reply_body, json_body, sizeof(s_llm_reply_body) - 1);
        s_llm_reply_body[sizeof(s_llm_reply_body) - 1] = '\0';
        s_llm_reply_state = 1;
    } else {
        s_llm_reply_body[0] = '\0';
        s_llm_reply_state = 2;
    }
}

extern "C" void venom_apply_persona(int intent, float impulse, float openness, float curiosity,
                                    float attachment, const char *notes)
{
    s_llm.seedPersona(intent >= 0 ? (V3Intent)intent : INTENT_IDLE, impulse, openness, curiosity,
                      attachment, notes);
}

extern "C" void venom_set_net_info(const char *ip)
{
    s_renderer.setNetInfo(ip);
}

extern "C" void venom_hud(const char *text, float seconds)
{
    if (!text) {
        return;
    }
    strncpy(s_hud_text, text, sizeof(s_hud_text) - 1);
    s_hud_text[sizeof(s_hud_text) - 1] = '\0';
    s_hud_timer = seconds > 0.0f ? seconds : 2.0f;
}
