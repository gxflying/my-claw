idf_component_register(
    SRCS "mqtt_bridge.c" "cmd_parser.c"
    INCLUDE_DIRS "include"
    REQUIRES mqtt json esp_wifi nvs_flash driver llm_client feishu_bridge
)
