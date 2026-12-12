idf_component_register(SRCS "app_motion.c"
    INCLUDE_DIRS "include"
    REQUIRES esp-mosaico-bsp
    PRIV_REQUIRES freertos log)
