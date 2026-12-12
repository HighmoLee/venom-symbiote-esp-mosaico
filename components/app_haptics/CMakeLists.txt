idf_component_register(SRCS "app_haptics.c"
    INCLUDE_DIRS "include"
    REQUIRES esp-mosaico-bsp
    PRIV_REQUIRES esp_timer log)
