idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES http_client llm_client gpio_ctrl mqtt_bridge feishu_bridge nvs_flash esp_wifi esp_event
)
