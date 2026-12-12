// SPDX-License-Identifier: Apache-2.0
#include "app_llm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_net.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "mosaico_shared.h"
#include "nvs.h"
#include "venom_bridge.h"

static const char *TAG = "app_llm";

#define LLM_PAYLOAD_MAX 2048
#define LLM_RESPONSE_MAX 6144
#define LLM_TASK_STACK 16384 /* mbedTLS handshake needs far more than 8 KB */
#define LLM_TASK_PRIORITY 3
#define LLM_NVS_NAMESPACE "pet_llm"

#define DEFAULT_LLM_URL "https://api.deepseek.com/chat/completions"
#define DEFAULT_LLM_MODEL "deepseek-chat"

static app_llm_config_t s_config;
static bool s_configured;
static volatile unsigned s_requests_sent;
static char s_last_content[240];
static volatile int s_last_status = -100;
static volatile unsigned s_requests_failed;
static QueueHandle_t s_requests;

typedef struct {
    char body[LLM_PAYLOAD_MAX];
} llm_request_t;

/* Bounded copy that keeps the compiler's truncation check quiet. */
static void copy_field(char *dst, size_t capacity, const char *src)
{
    if (dst == NULL || capacity == 0) {
        return;
    }
    if (src == NULL) {
        dst[0] = '\0';
        return;
    }
    size_t length = strlen(src);
    if (length >= capacity) {
        length = capacity - 1;
    }
    memcpy(dst, src, length);
    dst[length] = '\0';
}

/* Decode the "content" string of an OpenAI-compatible chat response into plain
 * UTF-8 (it is itself a JSON string holding a JSON object). */
static bool extract_content(const char *body, char *out, size_t capacity)
{
    const char *p = strstr(body, "\"content\"");
    if (p == NULL) {
        return false;
    }
    p = strchr(p, ':');
    if (p == NULL) {
        return false;
    }
    ++p;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') ++p;
    if (*p != '"') {
        return false;
    }
    ++p;
    size_t used = 0;
    while (*p && *p != '"' && used + 1 < capacity) {
        if (*p == '\\' && p[1]) {
            ++p;
            switch (*p) {
            case 'n': out[used++] = '\n'; ++p; break;
            case 't': out[used++] = '\t'; ++p; break;
            case 'r': out[used++] = '\r'; ++p; break;
            case 'u': {
                unsigned cp = 0;
                for (int i = 1; i <= 4 && p[i]; ++i) {
                    const char c = p[i];
                    cp <<= 4;
                    if (c >= '0' && c <= '9') cp |= (unsigned)(c - '0');
                    else if (c >= 'a' && c <= 'f') cp |= (unsigned)(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') cp |= (unsigned)(c - 'A' + 10);
                }
                if (used + 4 < capacity) {
                    if (cp < 0x80) {
                        out[used++] = (char)cp;
                    } else if (cp < 0x800) {
                        out[used++] = (char)(0xC0 | (cp >> 6));
                        out[used++] = (char)(0x80 | (cp & 0x3F));
                    } else {
                        out[used++] = (char)(0xE0 | (cp >> 12));
                        out[used++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                        out[used++] = (char)(0x80 | (cp & 0x3F));
                    }
                }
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

static bool post_and_apply(const char *payload)
{
    static char response[LLM_RESPONSE_MAX];
    ESP_LOGI(TAG, "request start (heap %u, stack %u)",
             (unsigned)esp_get_free_heap_size(),
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    esp_http_client_config_t config = {
        .url = s_config.url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 1024,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return false;
    }
    char auth[200];
    snprintf(auth, sizeof(auth), "Bearer %s", s_config.key);
    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Authorization", auth);
    mbedtls_platform_zeroize(auth, sizeof(auth));

    const int payload_length = (int)strlen(payload);
    bool ok = false;
    if (esp_http_client_open(client, payload_length) == ESP_OK) {
        if (esp_http_client_write(client, payload, payload_length) == payload_length) {
            esp_http_client_fetch_headers(client);
            const int status = esp_http_client_get_status_code(client);
            int total = 0;
            while (total < (int)sizeof(response) - 1) {
                const int read = esp_http_client_read(client, response + total,
                                                      (int)sizeof(response) - 1 - total);
                if (read <= 0) {
                    break;
                }
                total += read;
            }
            response[total] = '\0';
            s_last_status = status;
            if (status == 200) {
                char content[LLM_RESPONSE_MAX];
                if (extract_content(response, content, sizeof(content))) {
                    strncpy(s_last_content, content, sizeof(s_last_content) - 1);
                    s_last_content[sizeof(s_last_content) - 1] = '\0';
                    venom_llm_apply_response(content);
                    ok = true;
                }
            }
            if (!ok) {
                ESP_LOGW(TAG, "request failed (status %d, %d bytes)", status, total);
            } else {
                ESP_LOGI(TAG, "reply accepted (%d bytes)", total);
            }
            mbedtls_platform_zeroize(response, sizeof(response));
        }
        esp_http_client_close(client);
    }
    esp_http_client_cleanup(client);
    if (!ok) {
        ++s_requests_failed;
        venom_llm_apply_response(NULL);
    }
    return ok;
}

static void llm_task(void *arg)
{
    (void)arg;
    llm_request_t request;
    while (true) {
        if (xQueueReceive(s_requests, &request, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (!app_net_online()) {
            venom_llm_apply_response(NULL);
            continue;
        }
        ESP_LOGI(TAG, "requesting consciousness update");
        printf("[link] worker picked a request\n");
        ++s_requests_sent;
        post_and_apply(request.body);
        mbedtls_platform_zeroize(&request, sizeof(request));
    }
}

/* Called from the render task: queue and return immediately. */
/* Called from the render task: queue and return immediately. The payload is
 * staged in a file-scope buffer because it is 2 KB and the caller's stack is
 * small; only the render task ever calls this. */
static llm_request_t s_send_buf;
static bool llm_sender(const char *payload)
{
    if (!s_configured || payload == NULL || s_requests == NULL) {
        printf("[link] sender rejected: configured=%d payload=%p queue=%p\n",
               (int)s_configured, (const void *)payload, (void *)s_requests);
        return false;
    }
    const size_t length = strlen(payload);
    if (length >= sizeof(s_send_buf.body)) {
        return false;
    }
    memcpy(s_send_buf.body, payload, length + 1);
    if (xQueueSend(s_requests, &s_send_buf, 0) != pdTRUE) {
        printf("[link] queue full, request dropped\n");
        return false;
    }
    return true;
}

static void load_config(void)
{
    memset(&s_config, 0, sizeof(s_config));
    /* Web-based key entry is disabled for now, so the stored copy is not read at
     * boot: the credential comes from Vibe Mode's shared information instead. */
    ESP_LOGI(TAG, "config: reading shared information");
    mosaico_shared_get("llm_api_key", s_config.key, sizeof(s_config.key));
    if (s_config.url[0] == '\0') {
        if (mosaico_shared_get("llm_url", s_config.url, sizeof(s_config.url)) != ESP_OK ||
            s_config.url[0] == '\0') {
            copy_field(s_config.url, sizeof(s_config.url), DEFAULT_LLM_URL);
        }
    }
    if (s_config.model[0] == '\0') {
        if (mosaico_shared_get("llm_model", s_config.model, sizeof(s_config.model)) != ESP_OK ||
            s_config.model[0] == '\0') {
            copy_field(s_config.model, sizeof(s_config.model), DEFAULT_LLM_MODEL);
        }
    }
}

esp_err_t app_llm_start(void)
{
    if (s_requests != NULL) {
        return ESP_OK;
    }
    load_config();
    venom_llm_set_model(s_config.model);
    if (s_config.key[0] == '\0') {
        ESP_LOGW(TAG, "no llm_api_key configured; using local inner voice");
        return ESP_ERR_NOT_FOUND;
    }
    s_requests = xQueueCreate(1, sizeof(llm_request_t));
    if (s_requests == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(llm_task, "pet_llm", LLM_TASK_STACK, NULL, LLM_TASK_PRIORITY, NULL) !=
        pdPASS) {
        vQueueDelete(s_requests);
        s_requests = NULL;
        return ESP_ERR_NO_MEM;
    }
    s_configured = true;
    venom_set_llm_sender(llm_sender);
    ESP_LOGI(TAG, "consciousness transport ready (%s)", s_config.model);
    return ESP_OK;
}

esp_err_t app_llm_apply_config(const app_llm_config_t *config)
{
    if (config == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    app_llm_config_t next;
    memset(&next, 0, sizeof(next));
    copy_field(next.key, sizeof(next.key), config->key);
    copy_field(next.url, sizeof(next.url),
               config->url[0] ? config->url : DEFAULT_LLM_URL);
    copy_field(next.model, sizeof(next.model),
               config->model[0] ? config->model : DEFAULT_LLM_MODEL);

    nvs_handle_t handle;
    if (nvs_open(LLM_NVS_NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
        return ESP_FAIL;
    }
    nvs_set_str(handle, "key", next.key);
    nvs_set_str(handle, "url", next.url);
    nvs_set_str(handle, "model", next.model);
    const esp_err_t commit = nvs_commit(handle);
    nvs_close(handle);
    if (commit != ESP_OK) {
        return commit;
    }
    s_config = next;
    venom_llm_set_model(s_config.model);
    if (!s_configured && s_config.key[0] != '\0') {
        s_requests = xQueueCreate(1, sizeof(llm_request_t));
        if (s_requests != NULL &&
            xTaskCreate(llm_task, "pet_llm", LLM_TASK_STACK, NULL, LLM_TASK_PRIORITY, NULL) ==
                pdPASS) {
            s_configured = true;
            venom_set_llm_sender(llm_sender);
        }
    }
    ESP_LOGI(TAG, "configuration updated (%s)", s_config.model);
    return ESP_OK;
}

void app_llm_get_config(app_llm_config_t *out)
{
    if (out != NULL) {
        *out = s_config;
    }
}

int app_llm_last_status(void)
{
    return s_last_status;
}

const char *app_llm_last_content(void)
{
    return s_last_content;
}

unsigned app_llm_requests(void)
{
    return s_requests_sent;
}

unsigned app_llm_failures(void)
{
    return s_requests_failed;
}

bool app_llm_ready(void)
{
    return s_configured && app_net_online();
}

const char *app_llm_model(void)
{
    return s_config.model;
}

int app_llm_probe(void)
{
    if (s_config.key[0] == '\0') {
        return -1; /* no key configured */
    }
    if (!app_net_online()) {
        return -2; /* station not associated */
    }
    char payload[320];
    snprintf(payload, sizeof(payload),
             "{\"model\":\"%s\",\"max_tokens\":1,\"messages\":[{\"role\":\"user\","
             "\"content\":\"ping\"}]}",
             s_config.model);

    esp_http_client_config_t config = {
        .url = s_config.url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 12000,
        .buffer_size = 512,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return -3;
    }
    char auth[200];
    snprintf(auth, sizeof(auth), "Bearer %s", s_config.key);
    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    esp_http_client_set_header(client, "Authorization", auth);
    mbedtls_platform_zeroize(auth, sizeof(auth));

    int status = -4;
    if (esp_http_client_open(client, (int)strlen(payload)) == ESP_OK) {
        if (esp_http_client_write(client, payload, (int)strlen(payload)) ==
            (int)strlen(payload)) {
            esp_http_client_fetch_headers(client);
            status = esp_http_client_get_status_code(client);
        }
        esp_http_client_close(client);
    }
    esp_http_client_cleanup(client);
    ESP_LOGI(TAG, "probe result status=%d", status);
    return status;
}
