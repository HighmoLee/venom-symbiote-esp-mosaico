// SPDX-License-Identifier: Apache-2.0
/* Consciousness state provider.
 *
 * Mirrors the upstream LLMClient: a request is scheduled from the main loop,
 * carried out asynchronously (the device injects an HTTP transport) and, when
 * that is unavailable or fails, answered by the same local heuristics upstream
 * uses offline. The heuristics pick one of four groups of authored inner-voice
 * lines based on the current physiology.
 */
#include "LLMClient.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef SIM_HOST
#define LLM_INTERVAL_AWAKE_S 1800.0f /* upstream: 30 minutes awake */
#define LLM_INTERVAL_SLEEP_S 2700.0f /* upstream: 45 minutes asleep */
#else
/* The host simulator compresses the cadence so the behaviour can be observed. */
#define LLM_INTERVAL_AWAKE_S 20.0f
#define LLM_INTERVAL_SLEEP_S 30.0f
#endif
#define LLM_MIN_INTERVAL_S 1200.0f
#define LLM_MIN_INTERVAL_FORCED_S 600.0f
/* Upstream had no explicit timeout because the request ran in a task; ours has
 * to give up so a dropped connection cannot freeze the consciousness state. */
#define LLM_REPLY_TIMEOUT_S 25.0f

static const char *kDreamNotes[] = {
    "深空回响，克林塔蜂巢意识正跨越群星。",
    "深层沉睡，始祖深渊的共生脉动正在同频。",
    "母星母巢的低语在休眠液核中回荡。",
};
static const char *kStressNotes[] = {
    "容器剧烈震荡，震颤穿透了我的液核。",
    "收缩伪足，探测到外部强烈的晃动威胁。",
    "玻璃外剧烈颤动，必须寻找掩蔽角落。",
};
static const char *kCuriousNotes[] = {
    "光线透入玻璃，想近距离审视外面的观察者。",
    "感应到温热的注视，伪足贴向玻璃边缘。",
    "液化躯体向上延伸，窥视外面的庞大世界。",
};
static const char *kCalmNotes[] = {
    "静谧共鸣，液态身躯静静贴在玻璃内壁。",
    "节律舒缓，我在宁静的黑暗中静默注视。",
    "表面张力平稳，安静消化着周围的能量。",
};

static const char *pick(const char *const *lines, int count)
{
    return lines[rand() % count];
}

void LLMClient::setModel(const char *model)
{
    if (model == nullptr || model[0] == '\0') {
        return;
    }
    strncpy(model_, model, sizeof(model_) - 1);
    model_[sizeof(model_) - 1] = '\0';
}

/* ---- Minimal flat-JSON reader -------------------------------------------
 * The reply is a single flat object of strings and numbers, so a full parser
 * would be overkill. Strings may carry \" \\ \n and \uXXXX escapes (some
 * gateways escape non-ASCII), which are decoded into UTF-8. */

static const char *json_value(const char *json, const char *key)
{
    if (!json || !key) return nullptr;
    char needle[48];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    const char *p = strstr(json, needle);
    if (!p) return nullptr;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    if (*p != ':') return nullptr;
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    return p;
}

static void utf8_append(char *out, size_t capacity, size_t *used, unsigned cp)
{
    if (*used + 4 >= capacity) return;
    if (cp < 0x80) {
        out[(*used)++] = (char)cp;
    } else if (cp < 0x800) {
        out[(*used)++] = (char)(0xC0 | (cp >> 6));
        out[(*used)++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[(*used)++] = (char)(0xE0 | (cp >> 12));
        out[(*used)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[(*used)++] = (char)(0x80 | (cp & 0x3F));
    }
}

static bool json_string(const char *json, const char *key, char *out, size_t capacity)
{
    const char *p = json_value(json, key);
    if (!p || *p != '"') return false;
    ++p;
    size_t used = 0;
    while (*p && *p != '"' && used + 1 < capacity) {
        if (*p == '\\' && p[1]) {
            ++p;
            switch (*p) {
            case 'n': out[used++] = '\n'; ++p; break;
            case 't': out[used++] = '\t'; ++p; break;
            case 'r': out[used++] = '\r'; ++p; break;
            case 'b': out[used++] = '\b'; ++p; break;
            case 'f': out[used++] = '\f'; ++p; break;
            case 'u': {
                unsigned cp = 0;
                for (int i = 1; i <= 4 && p[i]; ++i) {
                    const char c = p[i];
                    cp <<= 4;
                    if (c >= '0' && c <= '9') cp |= (unsigned)(c - '0');
                    else if (c >= 'a' && c <= 'f') cp |= (unsigned)(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') cp |= (unsigned)(c - 'A' + 10);
                }
                utf8_append(out, capacity, &used, cp);
                p += 5;
                break;
            }
            default: out[used++] = *p; ++p; break;
            }
            continue;
        }
        out[used++] = *p++;
    }
    out[used] = '\0';
    return used > 0;
}

static bool json_number(const char *json, const char *key, float *out)
{
    const char *p = json_value(json, key);
    if (!p) return false;
    char *end = nullptr;
    const float value = strtof(p, &end);
    if (end == p) return false;
    *out = value;
    return true;
}

static float clamp01(float v)
{
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

void LLMClient::init()
{
    clock_s_ = 0.0f;
    last_request_s_ = -1000.0f;
    in_flight_ = false;
}

std::string LLMClient::buildPayload() const
{
    /* Same shape as upstream: one system message defining the persona and the
     * strict JSON contract, one user message with the current state. */
    static const char *kSystem =
        "You are the distant Klyntar Symbiote Hivemind (Mother Planet) communing across light-years with a young symbiote inside a glass device. "
        "The young symbiote's real-time behavior and emotions are already handled locally; DO NOT decide actions or emotions. "
        "Your sole role is to provide deep cosmic hivemind resonance: a short first-person inner monologue (notes) and subtle long-term bond shifts. "
        "Output strictly a single valid JSON object without markdown fences:\n"
        "{\n"
        "  \"expression_urge\": 0.0-1.0,\n"
        "  \"resentment_delta\": -0.15-0.15,\n"
        "  \"trust_delta\": -0.15-0.15,\n"
        "  \"notes\": \"简短第一人称中文意识流独白(母星低语/宿主观察感悟)，18字以内，例如：群星在玻璃外低语，宿主的脉动很温暖。\"\n"
        "}";

    char user[256];
    snprintf(user, sizeof(user),
             "Local state summary: energy=%.2f, attachment=%.2f, behavior=%s, "
             "local_emotion_desire=%s. Send hivemind communion.",
             request_buf_.energy, request_buf_.attachment, request_buf_.current_behavior,
             request_buf_.recent_events);

    /* Escape the two strings into the JSON body (they are internal ASCII). */
    std::string payload;
    payload.reserve(1800);
    payload += "{\"model\":\"";
    payload += model_;
    payload += "\",\"temperature\":0.7,\"max_tokens\":240,\"messages\":[";
    payload += "{\"role\":\"system\",\"content\":\"";
    for (const char *c = kSystem; *c; ++c) {
        if (*c == '"' || *c == '\\') payload += '\\';
        payload += *c;
    }
    payload += "\"},{\"role\":\"user\",\"content\":\"" + std::string(user) + "\"}]}";
    return payload;
}

void LLMClient::update(float dt)
{
    clock_s_ += dt;

    if (in_flight_) {
        if (request_buf_.has_request) {
            printf("[mind] request queued behind an in-flight reply (%.1fs)\n",
                   (double)in_flight_s_);
        }
        in_flight_s_ += dt;
        if (in_flight_s_ > LLM_REPLY_TIMEOUT_S) {
            in_flight_ = false;
            runLocalHeuristicFallback(request_buf_.stress, request_buf_.curiosity,
                                      request_buf_.comfort, request_buf_.attachment,
                                      request_buf_.current_behavior, request_buf_.recent_events);
        }
        return;
    }

    if (!request_buf_.has_request) {
        return;
    }
    request_buf_.has_request = false;

    if (transport_ != nullptr) {
        const std::string payload = buildPayload();
        if (transport_(payload.c_str())) {
            in_flight_ = true;
            in_flight_s_ = 0.0f;
            return;
        }
    }
    printf("[mind] no transport, local fallback\n");
    runLocalHeuristicFallback(request_buf_.stress, request_buf_.curiosity, request_buf_.comfort,
                              request_buf_.attachment, request_buf_.current_behavior,
                              request_buf_.recent_events);
}

void LLMClient::requestConsciousnessUpdate(float energy, float stress, float curiosity,
                                           float comfort, float attachment,
                                           const char *current_behavior,
                                           const char *recent_events, bool force_event)
{
    if (clock_s_ < backoff_until_s_) {
        printf("[mind] req blocked: backoff\n");
        return;
    }
    const float min_interval = force_event ? LLM_MIN_INTERVAL_FORCED_S : LLM_MIN_INTERVAL_S;
    if (clock_s_ - last_request_s_ < min_interval) {
        printf("[mind] req blocked: throttle %.0fs < %.0fs\n",
               (double)(clock_s_ - last_request_s_), (double)min_interval);
        return;
    }
    last_request_s_ = clock_s_;

    request_buf_.has_request = true;
    request_buf_.energy = energy;
    request_buf_.stress = stress;
    request_buf_.curiosity = curiosity;
    request_buf_.comfort = comfort;
    request_buf_.attachment = attachment;
    if (current_behavior) {
        strncpy(request_buf_.current_behavior, current_behavior, 31);
        request_buf_.current_behavior[31] = '\0';
    }
    if (recent_events) {
        strncpy(request_buf_.recent_events, recent_events, 31);
        request_buf_.recent_events[31] = '\0';
    }
}

ConsciousnessStateV3 LLMClient::getLatestState()
{
    ConsciousnessStateV3 copy = latest_state_;
    latest_state_.has_new_update = false;
    return copy;
}

void LLMClient::seedPersona(V3Intent intent, float impulse, float openness, float notes_curiosity,
                            float notes_attachment, const char *notes)
{
    latest_state_.primary_intent = intent;
    latest_state_.impulse_strength = impulse;
    latest_state_.social_openness = openness;
    latest_state_.trust_delta = notes_curiosity * 0.05f;
    latest_state_.resentment_delta = notes_attachment < 0.0f ? notes_attachment * 0.05f : 0.0f;
    if (notes) {
        strncpy(latest_state_.notes, notes, sizeof(latest_state_.notes) - 1);
        latest_state_.notes[sizeof(latest_state_.notes) - 1] = '\0';
    }
}

bool LLMClient::parseResponse(const char *body)
{
    if (body == nullptr) return false;
    /* Upstream strips a markdown fence / prose around the JSON object. */
    const char *start = strchr(body, '{');
    const char *end = strrchr(body, '}');
    if (start == nullptr || end == nullptr || end <= start) {
        printf("[mind] reply has no JSON object, falling back\n");
        return false;
    }

    /* Hivemind schema: only notes + two small deltas + expression_urge.
     * Behaviour and emotion are decided locally by the student net now, so
     * the remaining fields of the state are intentionally left untouched.
     * Defaults mirror upstream's ArduinoJson "| default" expressions. */
    ConsciousnessStateV3 next = latest_state_;
    float value = 0.0f;
    next.expression_urge = json_number(body, "expression_urge", &value) ? clamp01(value) : 0.25f;
    next.resentment_delta = json_number(body, "resentment_delta", &value) ? value : 0.0f;
    next.trust_delta = json_number(body, "trust_delta", &value) ? value : 0.02f;

    char notes[sizeof(next.notes)];
    if (json_string(body, "notes", notes, sizeof(notes))) {
        strncpy(next.notes, notes, sizeof(next.notes) - 1);
        next.notes[sizeof(next.notes) - 1] = '\0';
    } else {
        strncpy(next.notes, "深空低语在液核中回荡。", sizeof(next.notes) - 1);
        next.notes[sizeof(next.notes) - 1] = '\0';
    }
    next.has_new_update = true;
    latest_state_ = next;
    printf("[mind] hivemind reply: notes=%s\n", latest_state_.notes);
    return true;
}

void LLMClient::applyTransportReply(const char *body)
{
    in_flight_ = false;
    in_flight_s_ = 0.0f;
    if (body != nullptr && parseResponse(body)) {
        return;
    }
    /* Transport failed or the reply was unusable: keep the pet alive locally. */
    runLocalHeuristicFallback(request_buf_.stress, request_buf_.curiosity, request_buf_.comfort,
                              request_buf_.attachment, request_buf_.current_behavior,
                              request_buf_.recent_events);
}

void LLMClient::runLocalHeuristicFallback(float stress, float curiosity, float comfort,
                                          float attachment, const char *behavior,
                                          const char *events)
{
    if (events && (strstr(events, "klyntar") || strstr(events, "dream") ||
                   (behavior && strstr(behavior, "SLEEP")))) {
        strncpy(latest_state_.emotional_shift, "calm", sizeof(latest_state_.emotional_shift) - 1);
        latest_state_.primary_intent = INTENT_IDLE;
        latest_state_.secondary_intent = INTENT_IDLE;
        latest_state_.impulse_strength = 0.08f;
        latest_state_.expression_urge = 0.05f;
        latest_state_.resentment_delta = -0.01f;
        latest_state_.trust_delta = 0.02f;
        strncpy(latest_state_.notes, pick(kDreamNotes, 3), sizeof(latest_state_.notes) - 1);
    } else if (stress > 0.65f) {
        strncpy(latest_state_.emotional_shift, "agitated",
                sizeof(latest_state_.emotional_shift) - 1);
        latest_state_.primary_intent = INTENT_AVOID_OBSERVER;
        latest_state_.secondary_intent = INTENT_SEEK_SAFETY;
        latest_state_.impulse_strength = 0.85f;
        latest_state_.expression_urge = 0.75f;
        latest_state_.resentment_delta = 0.08f;
        latest_state_.trust_delta = -0.05f;
        strncpy(latest_state_.notes, pick(kStressNotes, 3), sizeof(latest_state_.notes) - 1);
    } else if (curiosity > 0.55f && comfort > 0.40f) {
        strncpy(latest_state_.emotional_shift, "curious",
                sizeof(latest_state_.emotional_shift) - 1);
        latest_state_.primary_intent = INTENT_APPROACH_OBSERVER;
        latest_state_.secondary_intent =
            (attachment < 0.35f) ? INTENT_AVOID_OBSERVER : INTENT_WATCH_OBSERVER;
        latest_state_.impulse_strength = 0.60f;
        latest_state_.expression_urge = 0.45f;
        latest_state_.resentment_delta = -0.02f;
        latest_state_.trust_delta = 0.04f;
        strncpy(latest_state_.notes, pick(kCuriousNotes, 3), sizeof(latest_state_.notes) - 1);
    } else {
        strncpy(latest_state_.emotional_shift, "calm", sizeof(latest_state_.emotional_shift) - 1);
        latest_state_.primary_intent = INTENT_WATCH_OBSERVER;
        latest_state_.secondary_intent = INTENT_IDLE;
        latest_state_.impulse_strength = 0.30f;
        latest_state_.expression_urge = 0.15f;
        latest_state_.resentment_delta = -0.01f;
        latest_state_.trust_delta = 0.02f;
        strncpy(latest_state_.notes, pick(kCalmNotes, 3), sizeof(latest_state_.notes) - 1);
    }
    latest_state_.has_new_update = true;
}
