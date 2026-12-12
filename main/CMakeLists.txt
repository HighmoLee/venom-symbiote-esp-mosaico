idf_component_register(SRCS "main.c"
    PRIV_REQUIRES app_persona app_pet app_llm app_control esp_iris esp_mosaico_app_recovery nvs_flash log venom_core esp_timer freertos)
