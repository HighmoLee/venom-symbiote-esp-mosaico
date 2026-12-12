idf_component_register(SRCS "app_mirror.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_iris
    PRIV_REQUIRES heap freertos log)
