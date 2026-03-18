idf_component_register(
    SRCS "llm_client.c"
    INCLUDE_DIRS "include"
    REQUIRES http_client json nvs_flash
    PRIV_REQUIRES esp_timer
)
