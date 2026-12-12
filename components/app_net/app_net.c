// SPDX-License-Identifier: Apache-2.0
#include "app_net.h"

#include <stdio.h>
#include <string.h>

#include "app_config.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"

static const char *TAG = "app_net";

#define NET_RETRY_DELAY_MS 3000

static volatile bool s_online;
static volatile bool s_started;
static bool s_configured;
static char s_ssid[33];
static char s_password[65];
static char s_ip[16] = "-";

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_online = false;
        strncpy(s_ip, "-", sizeof(s_ip) - 1);
        /* Retry forever; a missing AP just leaves the pet offline. */
        vTaskDelay(pdMS_TO_TICKS(NET_RETRY_DELAY_MS));
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *event = (const ip_event_got_ip_t *)data;
        snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&event->ip_info.ip));
        s_online = true;
        ESP_LOGI(TAG, "station online at %s", s_ip);

        /* This router answers the PC's DNS queries but not the device's, so
         * resolution fails with EAI_FAIL. Put a public resolver first and keep
         * whatever DHCP handed out as the backup. */
        esp_netif_dns_info_t dhcp_dns;
        memset(&dhcp_dns, 0, sizeof(dhcp_dns));
        if (esp_netif_get_dns_info(event->esp_netif, ESP_NETIF_DNS_MAIN, &dhcp_dns) == ESP_OK) {
            ESP_LOGI(TAG, "dhcp dns main " IPSTR, IP2STR(&dhcp_dns.ip.u_addr.ip4));
        }
        static const uint8_t k_public_dns[][4] = {
            {223, 5, 5, 5},
            {1, 1, 1, 1},
        };
        esp_netif_dns_info_t entry;
        memset(&entry, 0, sizeof(entry));
        entry.ip.type = ESP_IPADDR_TYPE_V4;
        for (size_t i = 0; i < sizeof(k_public_dns) / sizeof(k_public_dns[0]); ++i) {
            memcpy(&entry.ip.u_addr.ip4.addr, k_public_dns[i], 4);
            esp_netif_set_dns_info(event->esp_netif,
                                   i == 0 ? ESP_NETIF_DNS_MAIN : ESP_NETIF_DNS_BACKUP, &entry);
            ESP_LOGI(TAG, "dns %s set to %u.%u.%u.%u", i == 0 ? "main" : "backup",
                     k_public_dns[i][0], k_public_dns[i][1], k_public_dns[i][2],
                     k_public_dns[i][3]);
        }
    }
}

esp_err_t app_net_start(void)
{
    if (s_started) {
        return ESP_OK;
    }
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "netif init failed (%s)", esp_err_to_name(err));
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "event loop failed (%s)", esp_err_to_name(err));
        return err;
    }
    if (esp_netif_create_default_wifi_sta() == NULL) {
        ESP_LOGW(TAG, "no station netif");
        return ESP_FAIL;
    }

    wifi_init_config_t init_config = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_config);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "wifi init failed (%s)", esp_err_to_name(err));
        return err;
    }
    /* The credentials come from Vibe Mode's shared information; keeping the
     * driver's copy in RAM avoids a second persistent copy of them. */
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL);

    wifi_config_t config;
    memset(&config, 0, sizeof(config));
    app_config_wifi_t credentials;
    const esp_err_t credential_err = app_config_load_wifi(&credentials);
    if (credential_err == ESP_OK) {
        memcpy(s_ssid, credentials.ssid, sizeof(s_ssid));
        s_ssid[sizeof(s_ssid) - 1] = '\0';
        memcpy(s_password, credentials.password, sizeof(s_password));
        s_password[sizeof(s_password) - 1] = '\0';
        mbedtls_platform_zeroize(&credentials, sizeof(credentials));
        s_configured = true;

        size_t ssid_len = strlen(s_ssid);
        if (ssid_len >= sizeof(config.sta.ssid)) {
            ssid_len = sizeof(config.sta.ssid) - 1;
        }
        memcpy(config.sta.ssid, s_ssid, ssid_len);
        size_t password_len = strlen(s_password);
        if (password_len >= sizeof(config.sta.password)) {
            password_len = sizeof(config.sta.password) - 1;
        }
        memcpy(config.sta.password, s_password, password_len);
        mbedtls_platform_zeroize(s_password, sizeof(s_password));
    } else {
        ESP_LOGW(TAG, "no shared Wi-Fi credentials (%s); station stays offline",
                 esp_err_to_name(credential_err));
    }
    config.sta.threshold.authmode = WIFI_AUTH_OPEN;

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err == ESP_OK && s_configured) {
        err = esp_wifi_set_config(WIFI_IF_STA, &config);
    }
    if (err == ESP_OK) {
        err = esp_wifi_start();
    }
    mbedtls_platform_zeroize(&config, sizeof(config));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "wifi start failed (%s)", esp_err_to_name(err));
        return err;
    }
    /* Modem sleep drops the unicast replies this device needs (DNS answers,
     * TCP handshakes) while broadcast DHCP still works, which looks exactly
     * like a broken network: getaddrinfo times out and every HTTP client fails.
     * The pet is mains powered, so trade the power saving for a working link. */
    esp_wifi_set_ps(WIFI_PS_NONE);
    s_started = true;
    if (s_configured) {
        ESP_LOGI(TAG, "connecting to saved network");
    }
    return ESP_OK;
}

bool app_net_online(void)
{
    return s_online;
}

bool app_net_configured(void)
{
    return s_configured;
}

const char *app_net_ip(void)
{
    return s_ip;
}

