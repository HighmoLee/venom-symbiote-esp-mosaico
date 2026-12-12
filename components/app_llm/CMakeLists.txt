idf_component_register(SRCS "app_llm.c"
    INCLUDE_DIRS "include"
    REQUIRES app_net venom_core esp_http_client mbedtls esp_mosaico_app_recovery
    PRIV_REQUIRES freertos log)
