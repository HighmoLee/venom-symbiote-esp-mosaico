idf_component_register(SRCS "app_pet.c"
    INCLUDE_DIRS "include"
    REQUIRES esp-mosaico-bsp esp_lcd esp_lcd_touch venom_core button app_mirror app_motion app_haptics app_mic app_net app_llm app_portal
    PRIV_REQUIRES esp_timer freertos log nvs_flash)
