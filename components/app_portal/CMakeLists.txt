idf_component_register(SRCS "app_portal.c"
    INCLUDE_DIRS "include"
    EMBED_FILES "portal.html"
    REQUIRES app_net app_llm venom_core esp_http_server lwip mbedtls
    PRIV_REQUIRES freertos log esp_timer)
