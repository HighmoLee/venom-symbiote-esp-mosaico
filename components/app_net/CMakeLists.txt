idf_component_register(SRCS "app_net.c"
    INCLUDE_DIRS "include"
    REQUIRES app_config esp_wifi esp_netif esp_event nvs_flash mbedtls
    PRIV_REQUIRES freertos log)
