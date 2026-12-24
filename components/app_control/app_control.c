// SPDX-License-Identifier: Apache-2.0
#include "app_control.h"

#include <stdio.h>
#include <string.h>

#include "app_llm.h"
#include "app_net.h"
#include "esp_iris.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "esp_log.h"
#include "venom_bridge.h"

static const char *TAG = "app_control";

#define CONTROL_SERVICE_ID 0x2010U
#define CONTROL_ACTION_METHOD 1U


static esp_err_t reply(uint8_t *response, size_t capacity, size_t *size, const char *text)
{
    if (response == NULL || size == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t length = strlen(text);
    if (length >= capacity) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(response, text, length);
    *size = length;
    return ESP_OK;
}

static esp_err_t action_rpc(const esp_iris_rpc_request_t *request, uint8_t *response,
                            size_t response_capacity, size_t *response_size, void *user_ctx)
{
    (void)user_ctx;
    if (request == NULL || request->payload == NULL || request->payload_size == 0) {
        return reply(response, response_capacity, response_size, "empty");
    }
    char action[96];
    const size_t length =
        request->payload_size < sizeof(action) - 1 ? request->payload_size : sizeof(action) - 1;
    memcpy(action, request->payload, length);
    action[length] = '\0';

    if (strcmp(action, "status") == 0) {
        char text[160];
        snprintf(text, sizeof(text), "%s wifi=%s ip=%s llm=%s model=%s",
                 venom_state_name(), app_net_online() ? "on" : "off", app_net_ip(),
                 app_llm_ready() ? "on" : "off", app_llm_model());
        return reply(response, response_capacity, response_size, text);
    }
    if (strncmp(action, "net:dns ", 8) == 0) {
        /* Resolve a host from the device itself: the PC and the device have
         * disagreed about DNS on some networks, and the answer decides whether
         * a TLS failure is the path or the address. */
        const char *host = action + 8;
        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo *res = NULL;
        const int rc = getaddrinfo(host, "443", &hints, &res);
        char text[96];
        if (rc != 0 || res == NULL) {
            snprintf(text, sizeof(text), "dns fail rc=%d", rc);
        } else {
            const struct sockaddr_in *addr = (const struct sockaddr_in *)res->ai_addr;
            snprintf(text, sizeof(text), "dns ok %s", inet_ntoa(addr->sin_addr));
            freeaddrinfo(res);
        }
        return reply(response, response_capacity, response_size, text);
    }
    if (strcmp(action, "student") == 0) {
        /* 126445d: the student-net output driving behaviour / monologue. */
        return reply(response, response_capacity, response_size, venom_student_summary());
    }
    if (strcmp(action, "screen") == 0) {
        /* 126445d: cracks / holes / glitch / breakthrough counters. */
        return reply(response, response_capacity, response_size, venom_screen_summary());
    }
    if (strcmp(action, "mind:raw") == 0) {
        return reply(response, response_capacity, response_size, app_llm_last_content());
    }
    if (strcmp(action, "bug:stat") == 0) {
        static const char *const kinds[] = {"firefly", "spider", "crawler", "flyer"};
        static const char *const states[] = {"free", "snared", "caught", "dead"};
        char text[192];
        size_t used = 0;
        int shown = 0;
        for (int i = 0; i < 4; ++i) {
            int type = -1;
            int state = -1;
            float x = 0.0f;
            float y = 0.0f;
            if (venom_bug_info(i, &type, &state, &x, &y) == 0) {
                break;
            }
            const int wrote = snprintf(text + used, sizeof(text) - used, "%s%s %s@%.0f,%.0f",
                                       shown > 0 ? " | " : "",
                                       (type >= 0 && type < 4) ? kinds[type] : "?",
                                       (state >= 0 && state < 4) ? states[state] : "?",
                                       (double)x, (double)y);
            if (wrote <= 0 || (size_t)wrote >= sizeof(text) - used) {
                break;
            }
            used += (size_t)wrote;
            ++shown;
        }
        if (shown == 0) {
            return reply(response, response_capacity, response_size, "no bug");
        }
        return reply(response, response_capacity, response_size, text);
    }
    if (strcmp(action, "mind:stat") == 0) {
        char text[200];
        snprintf(text, sizeof(text), "reqs=%u fail=%u http=%d llm=%s notes=%s",
                 app_llm_requests(), app_llm_failures(), app_llm_last_status(),
                 app_llm_ready() ? "on" : "off", venom_llm_notes());
        return reply(response, response_capacity, response_size, text);
    }
    if (strcmp(action, "llm:probe") == 0) {
        /* Proves whether the stored key is accepted. Blocks for a few seconds,
         * so call this RPC with a generous deadline. */
        const int status = app_llm_probe();
        char text[96];
        if (status == 200) {
            snprintf(text, sizeof(text), "ok 200 key accepted");
        } else if (status == 401 || status == 403) {
            snprintf(text, sizeof(text), "fail %d key rejected", status);
        } else if (status == -1) {
            snprintf(text, sizeof(text), "no key configured");
        } else if (status == -2) {
            snprintf(text, sizeof(text), "wifi offline");
        } else if (status < 0) {
            snprintf(text, sizeof(text), "transport error %d", status);
        } else {
            snprintf(text, sizeof(text), "http %d", status);
        }
        return reply(response, response_capacity, response_size, text);
    }

    /* Everything else belongs to the simulation task. */
    venom_post_action(action);
    return reply(response, response_capacity, response_size, "queued");
}

esp_err_t app_control_start(void)
{
    const esp_err_t err = esp_iris_rpc_register(CONTROL_SERVICE_ID, CONTROL_ACTION_METHOD,
                                                action_rpc, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "control RPC unavailable (%s)", esp_err_to_name(err));
        return err;
    }
    ESP_LOGI(TAG, "control RPC ready (0x%04X/1)", CONTROL_SERVICE_ID);
    return ESP_OK;
}
