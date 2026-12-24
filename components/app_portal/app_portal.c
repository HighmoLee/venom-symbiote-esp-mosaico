// SPDX-License-Identifier: Apache-2.0
#include "app_portal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app_llm.h"
#include "app_net.h"
#include "esp_chip_info.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "venom_bridge.h"

static const char *TAG = "app_portal";

#define PORTAL_HTTP_PORT 80
#define PORTAL_AP_IP "192.168.4.1"

extern const uint8_t portal_html_start[] asm("_binary_portal_html_start");
extern const uint8_t portal_html_end[] asm("_binary_portal_html_end");

static httpd_handle_t s_server;
static app_portal_status_fn s_status_source;

void app_portal_set_status_source(app_portal_status_fn source)
{
    s_status_source = source;
}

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

/* ----------------------------------------------------------------- status */

static void json_escape(const char *in, char *out, size_t capacity)
{
    size_t used = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && used + 7 < capacity; ++p) {
        if (*p == '"' || *p == '\\') {
            out[used++] = '\\';
            out[used++] = (char)*p;
        } else if (*p < 0x20) {
            used += (size_t)snprintf(out + used, capacity - used, "\\u%04x", *p);
        } else {
            out[used++] = (char)*p;
        }
    }
    out[used] = '\0';
}

static esp_err_t status_handler(httpd_req_t *req)
{
    app_portal_status_t status = {
        .state = venom_state_name(),
        .fps = 0.0f,
        .locked = false,
        .brightness = 0,
    };
    if (s_status_source != NULL) {
        s_status_source(&status);
    }
    char notes[400];
    json_escape(venom_llm_notes(), notes, sizeof(notes));
    /* 126445d additions: the student net's latest verdict and the screen-damage
     * counters (cracks / holes / glitch / breakthrough) for the debug page. */
    char mind[160];
    char screen[160];
    json_escape(venom_student_summary(), mind, sizeof(mind));
    json_escape(venom_screen_summary(), screen, sizeof(screen));

    char body[1200];
    snprintf(body, sizeof(body),
             "{\"state\":\"%s\",\"fps\":%.1f,\"locked\":%s,\"bright\":%d,"
             "\"wifi\":%s,\"ip\":\"%s\","
             "\"llm\":%s,\"model\":\"%s\","
             "\"mind\":\"%s\",\"screen\":\"%s\","
             "\"notes\":\"%s\",\"heap\":%u,\"uptime\":%lld}",
             status.state ? status.state : "-", (double)status.fps,
             status.locked ? "true" : "false", status.brightness,
             app_net_online() ? "true" : "false", app_net_ip(),
             app_llm_ready() ? "true" : "false",
             app_llm_model(), mind, screen, notes,
             (unsigned)esp_get_free_heap_size(),
             (long long)(esp_timer_get_time() / 1000000));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

/* ---------------------------------------------------------------- actions */

/* Returns a short human-readable result. Every simulation action is queued for
 * the render task: touching engine state from the HTTP task raced with the
 * 26 fps loop and could wedge the pet. */
static const char *run_action(const char *action)
{
    if (strncmp(action, "demo:", 5) == 0 || strncmp(action, "echo:", 5) == 0 ||
        strcmp(action, "bug") == 0 || strncmp(action, "hunt:", 5) == 0 ||
        strcmp(action, "hud") == 0 || strcmp(action, "theme") == 0 ||
        strncmp(action, "symbol:", 7) == 0 || strcmp(action, "stim") == 0 ||
        strcmp(action, "mind:now") == 0 ||
        /* 126445d screen/impact debug: impact = upstream BtnA strike, crack = old glass crack */
        strcmp(action, "impact") == 0 || strcmp(action, "crack") == 0 ||
        strcmp(action, "repair") == 0) {
        venom_post_action(action);
        return "已下发";
    }
    if (strcmp(action, "echo") == 0) {
        return "缺少文本";
    }
    return "未知动作";
}

static esp_err_t action_handler(httpd_req_t *req)
{
    char body[256];
    const int received = httpd_req_recv(req, body, sizeof(body) - 1);
    if (received <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "empty");
        return ESP_FAIL;
    }
    body[received] = '\0';
    const char *result = run_action(body);
    /* Bounce back to the UI when a browser form opens the URL directly. */
    if (req->content_len == 0) {
        httpd_resp_set_status(req, "303 See Other");
        httpd_resp_set_hdr(req, "Location", "/");
        return httpd_resp_send(req, NULL, 0);
    }
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, result, HTTPD_RESP_USE_STRLEN);
}

/* ----------------------------------------------------------------- config */

/* Minimal string extractor for the flat configuration body. */
static bool body_string(const char *json, const char *key, char *out, size_t capacity)
{
    char needle[24];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    const char *p = strstr(json, needle);
    if (p == NULL) {
        return false;
    }
    p = strchr(p, ':');
    if (p == NULL) {
        return false;
    }
    ++p;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p != '"') {
        return false;
    }
    ++p;
    size_t used = 0;
    while (*p && *p != '"' && used + 1 < capacity) {
        if (*p == '\\' && p[1]) {
            ++p;
            if (*p == 'n') {
                out[used++] = '\n';
            } else if (*p == 't') {
                out[used++] = '\t';
            } else {
                out[used++] = *p;
            }
            ++p;
            continue;
        }
        out[used++] = *p++;
    }
    out[used] = '\0';
    return true;
}


/* --------------------------------------------------------------- snapshot */


/* -------------------------------------------------------------- html/root */

static esp_err_t root_handler(httpd_req_t *req)
{
    const size_t length = (size_t)(portal_html_end - portal_html_start);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)portal_html_start, (ssize_t)length);
}

/* Anything else (captive-portal probes) lands on the UI. */
static esp_err_t fallback_handler(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "/");
    return httpd_resp_send(req, NULL, 0);
}

/* ------------------------------------------------------------------- api */


esp_err_t app_portal_start(void)
{
    if (s_server != NULL) {
        return ESP_OK;
    }
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = PORTAL_HTTP_PORT;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.max_uri_handlers = 8;
    config.stack_size = 8192;
    /* The BMP handler streams 691 KB; give the loop room to breathe. */
    config.recv_wait_timeout = 10;
    config.send_wait_timeout = 10;
    if (httpd_start(&s_server, &config) != ESP_OK) {
        ESP_LOGW(TAG, "http server failed to start");
        s_server = NULL;
        return ESP_FAIL;
    }


    static const httpd_uri_t root_uri = {.uri = "/", .method = HTTP_GET,
                                         .handler = root_handler};
    static const httpd_uri_t status_uri = {.uri = "/api/status", .method = HTTP_GET,
                                           .handler = status_handler};
    static const httpd_uri_t action_uri = {.uri = "/api/action", .method = HTTP_POST,
                                           .handler = action_handler};
    static const httpd_uri_t fallback_uri = {.uri = "/*", .method = HTTP_GET,
                                             .handler = fallback_handler};
    httpd_register_uri_handler(s_server, &root_uri);
    httpd_register_uri_handler(s_server, &status_uri);
    httpd_register_uri_handler(s_server, &action_uri);
    httpd_register_uri_handler(s_server, &fallback_uri);
    ESP_LOGI(TAG, "portal ready on %s", app_net_ip());
    return ESP_OK;
}


