idf_component_register(SRCS "app_control.c"
    INCLUDE_DIRS "include"
    REQUIRES app_net app_llm venom_core esp_iris
    PRIV_REQUIRES freertos log)
