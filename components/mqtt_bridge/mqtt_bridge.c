/*
 * Open CLAW - MQTT Bridge Implementation
 * 
 * MQTT 主题设计:
 *   openclaw/{device_id}/cmd     → 下行命令 (订阅)
 *   openclaw/{device_id}/status  → 上行状态 (发布)
 *   openclaw/{device_id}/llm     → LLM 对话 (发布/订阅)
 *   openclaw/{device_id}/sensor  → 传感器数据 (发布)
 */

#include <string.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "mqtt_client.h"
#include "esp_log.h"
#include "cJSON.h"

#include "mqtt_bridge.h"
#include "openclaw_types.h"

static const char *TAG = "mqtt-bridge";

#define DEVICE_ID "device01"

static esp_mqtt_client_handle_t s_mqtt_client = NULL;

/* ============ MQTT 事件处理 ============ */

static void mqtt_event_handler(void *handler_args, esp_event_base_t base,
                                int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;
    
    switch (event->event_id) {
        case MQTT_EVENT_CONNECTED:
            ESP_LOGI(TAG, "✓ MQTT 已连接");
            
            /* 订阅命令主题 */
            char cmd_topic[64];
            snprintf(cmd_topic, sizeof(cmd_topic), "openclaw/%s/cmd", DEVICE_ID);
            esp_mqtt_client_subscribe(s_mqtt_client, cmd_topic, 1);
            ESP_LOGI(TAG, "📡 订阅: %s", cmd_topic);
            
            /* 订阅 LLM 对话主题 */
            char llm_topic[64];
            snprintf(llm_topic, sizeof(llm_topic), "openclaw/%s/llm", DEVICE_ID);
            esp_mqtt_client_subscribe(s_mqtt_client, llm_topic, 1);
            ESP_LOGI(TAG, "📡 订阅: %s", llm_topic);
            
            /* 发布上线消息 */
            char status_topic[64];
            snprintf(status_topic, sizeof(status_topic), 
                     "openclaw/%s/status", DEVICE_ID);
            esp_mqtt_client_publish(s_mqtt_client, status_topic,
                "{\"status\":\"online\",\"device\":\"" DEVICE_ID "\",\"fw\":\"1.0.0\"}",
                0, 1, true);
            break;
            
        case MQTT_EVENT_DATA: {
            ESP_LOGI(TAG, "📩 MQTT 消息: topic=%.*s, data=%.*s",
                     event->topic_len, event->topic,
                     event->data_len, event->data);
            
            /* 解析主题，决定转发到哪个队列 */
            char topic[128] = {0};
            strncpy(topic, event->topic, 
                    event->topic_len < sizeof(topic) - 1 ? event->topic_len : sizeof(topic) - 1);
            
            char *data_str = strndup(event->data, event->data_len);
            
            if (strstr(topic, "/cmd")) {
                /* 解析 JSON 命令 → GPIO 队列 */
                cJSON *json = cJSON_Parse(data_str);
                if (json) {
                    cJSON *type = cJSON_GetObjectItem(json, "type");
                    cJSON *pin = cJSON_GetObjectItem(json, "pin");
                    cJSON *value = cJSON_GetObjectItem(json, "value");
                    
                    gpio_command_t gpio_cmd = {0};
                    if (type && cJSON_IsString(type)) {
                        if (strcmp(type->valuestring, "digital_write") == 0) {
                            gpio_cmd.type = GPIO_CMD_DIGITAL_WRITE;
                        } else if (strcmp(type->valuestring, "digital_read") == 0) {
                            gpio_cmd.type = GPIO_CMD_DIGITAL_READ;
                        } else if (strcmp(type->valuestring, "pwm") == 0) {
                            gpio_cmd.type = GPIO_CMD_PWM_SET;
                        } else if (strcmp(type->valuestring, "blink") == 0) {
                            gpio_cmd.type = GPIO_CMD_BLINK;
                        }
                    }
                    
                    if (pin) gpio_cmd.pin = pin->valueint;
                    if (value) gpio_cmd.value = value->valueint;
                    
                    xQueueSend(g_gpio_cmd_queue, &gpio_cmd, pdMS_TO_TICKS(1000));
                    cJSON_Delete(json);
                }
                
            } else if (strstr(topic, "/llm")) {
                /* 转发到 LLM 队列 */
                llm_command_t llm_cmd = { .type = LLM_CMD_CHAT };
                strncpy(llm_cmd.user_message, data_str, 
                        sizeof(llm_cmd.user_message) - 1);
                xQueueSend(g_llm_cmd_queue, &llm_cmd, pdMS_TO_TICKS(1000));
            }
            
            free(data_str);
            break;
        }
        
        case MQTT_EVENT_DISCONNECTED:
            ESP_LOGW(TAG, "⚠ MQTT 断开连接");
            break;
            
        case MQTT_EVENT_ERROR:
            ESP_LOGE(TAG, "✗ MQTT 错误");
            break;
            
        default:
            break;
    }
}

/* ============ 任务入口 ============ */

void mqtt_bridge_task(void *pvParameters)
{
    ESP_LOGI(TAG, "MQTT 桥接任务启动");
    
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = CONFIG_OPENCLAW_MQTT_BROKER_URI,
        .credentials.client_id = "openclaw-" DEVICE_ID,
        .session.last_will.topic = "openclaw/" DEVICE_ID "/status",
        .session.last_will.msg = "{\"status\":\"offline\",\"device\":\"" DEVICE_ID "\"}",
        .session.last_will.qos = 1,
        .session.last_will.retain = true,
        .network.reconnect_timeout_ms = 5000,
    };
    
    s_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(s_mqtt_client, ESP_EVENT_ANY_ID,
                                    mqtt_event_handler, NULL);
    esp_mqtt_client_start(s_mqtt_client);
    
    /* 处理上行消息 */
    mqtt_message_t out_msg;
    
    while (1) {
        if (xQueueReceive(g_mqtt_cmd_queue, &out_msg, 
                          pdMS_TO_TICKS(1000)) == pdTRUE) {
            if (s_mqtt_client) {
                esp_mqtt_client_publish(s_mqtt_client,
                    out_msg.topic, out_msg.payload,
                    0, out_msg.qos, false);
                ESP_LOGI(TAG, "📤 发布: %s → %s", out_msg.topic, out_msg.payload);
            }
        }
    }
}
