/*
 * Open CLAW Firmware - Main Entry Point
 * 
 * 基于 FreeRTOS 的边缘 AI Agent
 * 支持接入大模型 API，控制 GPIO 外设
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"

#include "wifi_manager.h"
#include "llm_client.h"
#include "gpio_ctrl.h"
#include "mqtt_bridge.h"
#include "cmd_parser.h"
#include "feishu_bridge.h"

static const char *TAG = "openclaw-main";

/* ============ 全局同步对象 ============ */

/* WiFi 连接状态事件组 */
static EventGroupHandle_t s_wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1

/* 消息队列: 各任务间通信 */
QueueHandle_t g_llm_cmd_queue;      /* LLM → 命令解析 */
QueueHandle_t g_gpio_cmd_queue;     /* 命令解析 → GPIO */
QueueHandle_t g_mqtt_cmd_queue;     /* MQTT → 命令解析 */
QueueHandle_t g_sensor_data_queue;  /* 传感器 → LLM/MQTT */
QueueHandle_t g_feishu_cmd_queue;   /* 飞书消息 → 队列 */
QueueHandle_t g_feishu_reply_queue; /* LLM 回复 → 飞书 */

/* NVS 中 API Key 的互斥锁 */
SemaphoreHandle_t g_nvs_mutex;

/* ============ WiFi 管理 ============ */

static int s_retry_num = 0;
static const int MAX_RETRY = 10;

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                                int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_retry_num < MAX_RETRY) {
            esp_wifi_connect();
            s_retry_num++;
            ESP_LOGI(TAG, "WiFi 重连中... (%d/%d)", s_retry_num, MAX_RETRY);
        } else {
            xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
            ESP_LOGE(TAG, "WiFi 连接失败，超过最大重试次数");
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "WiFi 已连接, IP: " IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_num = 0;
        xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init_sta(void)
{
    s_wifi_event_group = xEventGroupCreate();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t instance_any_id;
    esp_event_handler_instance_t instance_got_ip;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, &instance_any_id));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, &instance_got_ip));

    wifi_config_t wifi_config = {
        .sta = {
            .ssid = CONFIG_OPENCLAW_WIFI_SSID,
            .password = CONFIG_OPENCLAW_WIFI_PASSWORD,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        },
    };

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "WiFi STA 初始化完成，等待连接...");

    EventBits_t bits = xEventGroupWaitBits(
        s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
        pdFALSE, pdFALSE, portMAX_DELAY);

    if (bits & WIFI_CONNECTED_BIT) {
        ESP_LOGI(TAG, "✓ WiFi 连接成功: SSID=%s", CONFIG_OPENCLAW_WIFI_SSID);
    } else {
        ESP_LOGE(TAG, "✗ WiFi 连接失败");
    }
}

/* ============ 主入口 ============ */

void app_main(void)
{
    ESP_LOGI(TAG, "╔══════════════════════════════════════╗");
    ESP_LOGI(TAG, "║     Open CLAW Firmware v1.1.0        ║");
    ESP_LOGI(TAG, "║  FreeRTOS + Multi-LLM + Feishu + GPIO║");
    ESP_LOGI(TAG, "╚══════════════════════════════════════╝");

    /* 1. 初始化 NVS (存储 API Key 等配置) */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);
    ESP_LOGI(TAG, "✓ NVS 初始化完成");

    /* 2. 创建同步对象 */
    g_llm_cmd_queue    = xQueueCreate(16, sizeof(llm_command_t));
    g_gpio_cmd_queue   = xQueueCreate(16, sizeof(gpio_command_t));
    g_mqtt_cmd_queue   = xQueueCreate(16, sizeof(mqtt_message_t));
    g_sensor_data_queue = xQueueCreate(8, sizeof(sensor_data_t));
    g_feishu_cmd_queue = xQueueCreate(8, sizeof(feishu_msg_t));
    g_feishu_reply_queue = xQueueCreate(8, sizeof(feishu_msg_t));
    g_nvs_mutex        = xSemaphoreCreateMutex();

    if (!g_llm_cmd_queue || !g_gpio_cmd_queue || !g_mqtt_cmd_queue ||
        !g_sensor_data_queue || !g_feishu_cmd_queue || !g_feishu_reply_queue ||
        !g_nvs_mutex) {
        ESP_LOGE(TAG, "✗ 同步对象创建失败");
        return;
    }
    ESP_LOGI(TAG, "✓ 消息队列创建完成");

    /* 3. 初始化 WiFi */
    wifi_init_sta();

    /* 4. 初始化 GPIO 控制 */
    gpio_ctrl_init();
    ESP_LOGI(TAG, "✓ GPIO 控制初始化完成");

    /* 5. 启动 FreeRTOS 任务 */
    BaseType_t result;

    result = xTaskCreatePinnedToCore(
        llm_client_task, "llm_client",
        CONFIG_OPENCLAW_TASK_STACK_SIZE * 2,  /* LLM 需要更大栈 */
        NULL, 4, NULL, 1);
    ESP_LOGI(TAG, "  %s llm_client_task", result == pdPASS ? "✓" : "✗");

    result = xTaskCreatePinnedToCore(
        mqtt_bridge_task, "mqtt_bridge",
        CONFIG_OPENCLAW_TASK_STACK_SIZE,
        NULL, 3, NULL, 0);
    ESP_LOGI(TAG, "  %s mqtt_bridge_task", result == pdPASS ? "✓" : "✗");

    result = xTaskCreatePinnedToCore(
        gpio_ctrl_task, "gpio_ctrl",
        CONFIG_OPENCLAW_TASK_STACK_SIZE,
        NULL, 4, NULL, 1);
    ESP_LOGI(TAG, "  %s gpio_ctrl_task", result == pdPASS ? "✓" : "✗");

    result = xTaskCreatePinnedToCore(
        sensor_task, "sensor",
        CONFIG_OPENCLAW_TASK_STACK_SIZE,
        NULL, 2, NULL, 0);
    ESP_LOGI(TAG, "  %s sensor_task", result == pdPASS ? "✓" : "✗");

    result = xTaskCreatePinnedToCore(
        cmd_parser_task, "cmd_parser",
        CONFIG_OPENCLAW_TASK_STACK_SIZE,
        NULL, 3, NULL, 1);
    ESP_LOGI(TAG, "  %s cmd_parser_task", result == pdPASS ? "✓" : "✗");

    /* 6. 启动飞书桥接任务 */
    result = xTaskCreatePinnedToCore(
        feishu_bridge_task, "feishu_bridge",
        CONFIG_OPENCLAW_TASK_STACK_SIZE * 2,  /* 飞书需要较大栈 (HTTP Server) */
        NULL, 2, NULL, 0);
    ESP_LOGI(TAG, "  %s feishu_bridge_task", result == pdPASS ? "✓" : "✗");

    ESP_LOGI(TAG, "═══════════════════════════════════════");
    ESP_LOGI(TAG, " Open CLAW 启动完成！等待指令...");
    ESP_LOGI(TAG, "═══════════════════════════════════════");
}
