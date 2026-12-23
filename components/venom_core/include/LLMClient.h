/* Consciousness state provider for the symbiote.
 *
 * Upstream this is an LLM client: it posts the current physiology to an
 * OpenAI-compatible endpoint every few minutes and parses a strict JSON reply
 * into ConsciousnessStateV3 (intent, emotion, deltas and the inner-voice
 * "notes" shown by the mind-echo panel). When there is no network or no API key
 * the same request is answered by local heuristics instead.
 *
 * The transport is injected: the device registers a sender so the HTTP/TLS
 * details stay outside this component, and the host simulator simply never
 * registers one (every request then falls back locally). */
#pragma once
#include <string>

#include "arduino_shim.h"
#include "config.h"

struct ConsciousnessStateV3 {
    char emotional_shift[32] = "calm";
    V3Intent primary_intent = INTENT_WATCH_OBSERVER;
    V3Intent secondary_intent = INTENT_IDLE;
    char focus_target[32] = "observer";
    float impulse_strength = 0.3f;
    float expression_urge = 0.15f;
    float social_openness = 0.35f;
    float resentment_delta = 0.0f;
    float trust_delta = 0.02f;
    char notes[192] = "我们感知到了玻璃容器，以及外面的观察者。";
    bool has_new_update = false;
};

struct LLMRequestBuffer {
    bool has_request = false;
    float energy = 0.8f;
    float stress = 0.1f;
    float curiosity = 0.5f;
    float comfort = 0.8f;
    float attachment = 0.2f;
    char current_behavior[32] = "IDLE";
    char recent_events[32] = "calm";
};

/* Returns true when the payload was accepted for a later asynchronous reply. */
typedef bool (*LLMTransport)(const char *payload);

class LLMClient {
public:
    void init();
    void update(float dt);

    void requestConsciousnessUpdate(float energy, float stress, float curiosity, float comfort,
                                    float attachment, const char *current_behavior,
                                    const char *recent_events, bool force_event = false);

    /* Copies the current state and clears the one-shot update flag, so the
     * renderer sees has_new_update for exactly one frame (upstream behaviour). */
    ConsciousnessStateV3 getLatestState();
    const char *getLatestNotes() const { return latest_state_.notes; }

    /* Personality loaded from NVS at boot seeds the first state. */
    void seedPersona(V3Intent intent, float impulse, float openness, float curiosity,
                     float attachment, const char *notes);
    void seedState(const ConsciousnessStateV3 &state) { latest_state_ = state; }

    void setTransport(LLMTransport transport) { transport_ = transport; }
    bool hasTransport() const { return transport_ != nullptr; }
    /* Clears the throttle so the next scheduled request goes out immediately. */
    void forceNextRequest()
    {
        last_request_s_ = clock_s_ - 10000.0f;
        backoff_until_s_ = clock_s_;
    }
    void setModel(const char *model);
    /* Reply from the transport: a JSON body, or nullptr when it failed. */
    void applyTransportReply(const char *body);

    /* The cadence the bridge should use (awake / asleep). */
    float intervalFor(bool sleeping) const
    {
#ifdef SIM_HOST
        return sleeping ? 30.0f : 20.0f;
#else
        return sleeping ? 2700.0f : 1800.0f;
#endif
    }

private:
    ConsciousnessStateV3 latest_state_;
    LLMRequestBuffer request_buf_;
    LLMTransport transport_ = nullptr;
    char model_[48] = "deepseek-chat";
    bool in_flight_ = false;
    float in_flight_s_ = 0.0f;
    float clock_s_ = 0.0f;
    float last_request_s_ = -1000.0f;
    float backoff_until_s_ = -1000.0f;

    std::string buildPayload() const;
    bool parseResponse(const char *body);
    void runLocalHeuristicFallback(float stress, float curiosity, float comfort, float attachment,
                                   const char *behavior = "", const char *events = "");
};
