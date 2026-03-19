cmake_minimum_required(VERSION 3.16)

set(EXTRA_COMPONENT_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/components/http_client
    ${CMAKE_CURRENT_SOURCE_DIR}/components/llm_client
    ${CMAKE_CURRENT_SOURCE_DIR}/components/gpio_ctrl
    ${CMAKE_CURRENT_SOURCE_DIR}/components/mqtt_bridge
    ${CMAKE_CURRENT_SOURCE_DIR}/components/feishu_bridge
)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(openclaw-firmware)
