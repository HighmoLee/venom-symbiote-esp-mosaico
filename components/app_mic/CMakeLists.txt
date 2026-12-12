idf_component_register(SRCS "app_mic.c"
    INCLUDE_DIRS "include"
    REQUIRES esp-mosaico-bsp
    PRIV_REQUIRES esp_codec_dev freertos log)
