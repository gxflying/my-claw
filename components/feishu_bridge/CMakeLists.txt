idf_component_register(
    SRCS "feishu_bridge.c"
    INCLUDE_DIRS "include"
    REQUIRES json http_client nvs_flash esp_http_server mqtt
    PRIV_REQUIRES esp_timer
)
