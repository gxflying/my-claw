/*
 * Open CLAW - Command Parser Implementation
 * 
 * 串口 JSON 命令格式:
 *   GPIO 控制: {"cmd":"gpio","pin":2,"action":"on"}
 *   LED 闪烁: {"cmd":"blink","pin":2,"times":5}
 *   LLM 对话: {"cmd":"chat","msg":"帮我开灯"}
 *   设置 Key: {"cmd":"setkey","key":"sk-xxx"}
 *   状态查询: {"cmd":"status"}
 * 
 * 也支持 MQTT 桥接过来的命令
 */

#include <string.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "driver/uart.h"
#include "esp_log.h"
#include "cJSON.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "cmd_parser.h"
#include "openclaw_types.h"
#include "llm_client.h"
#include "feishu_bridge.h"

static const char *TAG = "cmd-parser";

#define DEVICE_ID "device01"
#define UART_PORT   UART_NUM_0
#define UART_BUF_SIZE 1024

/* ============ API Key 存储 ============ */

static esp_err_t save_api_key(const char *key)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("openclaw", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    
    err = nvs_set_str(nvs, "api_key", key);
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    nvs_close(nvs);
    
    ESP_LOGI(TAG, "✓ API Key 已保存");
    return err;
}

/* ============ 命令解析 ============ */

static void process_json_command(const char *json_str)
{
    cJSON *json = cJSON_Parse(json_str);
    if (!json) {
        ESP_LOGW(TAG, "无效 JSON: %.50s...", json_str);
        return;
    }
    
    cJSON *cmd = cJSON_GetObjectItem(json, "cmd");
    if (!cmd || !cJSON_IsString(cmd)) {
        cJSON_Delete(json);
        return;
    }
    
    const char *cmd_str = cmd->valuestring;
    ESP_LOGI(TAG, "🎯 命令: %s", cmd_str);
    
    if (strcmp(cmd_str, "gpio") == 0) {
        /* GPIO 命令 */
        cJSON *pin = cJSON_GetObjectItem(json, "pin");
        cJSON *action = cJSON_GetObjectItem(json, "action");
        
        gpio_command_t gpio_cmd = {0};
        gpio_cmd.type = GPIO_CMD_DIGITAL_WRITE;
        if (pin) gpio_cmd.pin = pin->valueint;
        
        if (action && cJSON_IsString(action)) {
            if (strcmp(action->valuestring, "on") == 0 ||
                strcmp(action->valuestring, "high") == 0) {
                gpio_cmd.value = 1;
            } else {
                gpio_cmd.value = 0;
            }
        }
        
        xQueueSend(g_gpio_cmd_queue, &gpio_cmd, pdMS_TO_TICKS(1000));
        
    } else if (strcmp(cmd_str, "blink") == 0) {
        /* 闪烁命令 */
        cJSON *pin = cJSON_GetObjectItem(json, "pin");
        cJSON *times = cJSON_GetObjectItem(json, "times");
        cJSON *interval = cJSON_GetObjectItem(json, "interval_ms");
        
        gpio_command_t gpio_cmd = {
            .type = GPIO_CMD_BLINK,
            .pin = pin ? pin->valueint : CONFIG_OPENCLAW_GPIO_LED_PIN,
            .value = times ? times->valueint : 3,
            .duration_ms = interval ? interval->valueint : 500,
        };
        
        xQueueSend(g_gpio_cmd_queue, &gpio_cmd, pdMS_TO_TICKS(1000));
        
    } else if (strcmp(cmd_str, "chat") == 0) {
        /* LLM 对话命令 */
        cJSON *msg = cJSON_GetObjectItem(json, "msg");
        if (msg && cJSON_IsString(msg)) {
            llm_command_t llm_cmd = { .type = LLM_CMD_CHAT };
            strncpy(llm_cmd.user_message, msg->valuestring,
                    sizeof(llm_cmd.user_message) - 1);
            
            /* 检查是否有自定义 system prompt */
            cJSON *sys = cJSON_GetObjectItem(json, "system");
            if (sys && cJSON_IsString(sys)) {
                strncpy(llm_cmd.system_prompt, sys->valuestring,
                        sizeof(llm_cmd.system_prompt) - 1);
            }
            
            xQueueSend(g_llm_cmd_queue, &llm_cmd, pdMS_TO_TICKS(1000));
        }
        
    } else if (strcmp(cmd_str, "setkey") == 0) {
        /* 设置 API Key */
        cJSON *key = cJSON_GetObjectItem(json, "key");
        cJSON *provider = cJSON_GetObjectItem(json, "provider");
        if (key && cJSON_IsString(key)) {
            /* 通用 key */
            nvs_handle_t nvs;
            if (nvs_open("openclaw", NVS_READWRITE, &nvs) == ESP_OK) {
                const char *key_name = "api_key";
                if (provider && cJSON_IsNumber(provider)) {
                    switch (provider->valueint) {
                        case 1: key_name = "deepseek_key"; break;
                        case 2: key_name = "qwen_key";     break;
                        case 3: key_name = "opus_key";     break;
                        case 4: key_name = "custom_key";   break;
                    }
                }
                nvs_set_str(nvs, key_name, key->valuestring);
                nvs_commit(nvs);
                nvs_close(nvs);
                ESP_LOGI(TAG, "✓ API Key 已保存 (%s)", key_name);
            }
        }
        
    } else if (strcmp(cmd_str, "model") == 0) {
        /* 切换模型: {"cmd":"model","provider":0} 或 {"cmd":"model","provider":4,"endpoint":"...","model":"..."} */
        cJSON *prov = cJSON_GetObjectItem(json, "provider");
        cJSON *endpoint = cJSON_GetObjectItem(json, "endpoint");
        cJSON *model = cJSON_GetObjectItem(json, "model");
        
        if (prov && cJSON_IsNumber(prov)) {
            if (prov->valueint == 4 && endpoint && cJSON_IsString(endpoint)) {
                /* 自定义 API */
                llm_command_t llm_cmd = { .type = LLM_CMD_SET_ENDPOINT };
                if (model && cJSON_IsString(model)) {
                    snprintf(llm_cmd.user_message, sizeof(llm_cmd.user_message),
                             "%s|%s", endpoint->valuestring, model->valuestring);
                } else {
                    strncpy(llm_cmd.user_message, endpoint->valuestring,
                            sizeof(llm_cmd.user_message) - 1);
                }
                xQueueSend(g_llm_cmd_queue, &llm_cmd, pdMS_TO_TICKS(1000));
                ESP_LOGI(TAG, "→ 切换到自定义 API: %s", llm_cmd.user_message);
            } else {
                /* 预置供应商 */
                llm_command_t llm_cmd = { .type = LLM_CMD_SWITCH_MODEL };
                if (model && cJSON_IsString(model)) {
                    snprintf(llm_cmd.user_message, sizeof(llm_cmd.user_message),
                             "%d:%s", prov->valueint, model->valuestring);
                } else {
                    snprintf(llm_cmd.user_message, sizeof(llm_cmd.user_message),
                             "%d", prov->valueint);
                }
                xQueueSend(g_llm_cmd_queue, &llm_cmd, pdMS_TO_TICKS(1000));
                ESP_LOGI(TAG, "→ 切换模型供应商: %d", prov->valueint);
            }
        }
        
    } else if (strcmp(cmd_str, "feishu") == 0) {
        /* 配置飞书: {"cmd":"feishu","app_id":"cli_xxx","app_secret":"xxx"} */
        cJSON *app_id = cJSON_GetObjectItem(json, "app_id");
        cJSON *app_secret = cJSON_GetObjectItem(json, "app_secret");
        
        if (app_id && cJSON_IsString(app_id) && 
            app_secret && cJSON_IsString(app_secret)) {
            nvs_handle_t nvs;
            if (nvs_open("openclaw", NVS_READWRITE, &nvs) == ESP_OK) {
                nvs_set_str(nvs, "feishu_app_id", app_id->valuestring);
                nvs_set_str(nvs, "feishu_app_secret", app_secret->valuestring);
                nvs_commit(nvs);
                nvs_close(nvs);
                ESP_LOGI(TAG, "✓ 飞书凭证已保存，请重启设备以应用");
            }
        }
        
    } else if (strcmp(cmd_str, "status") == 0) {
        /* 状态查询 */
        ESP_LOGI(TAG, "─── 设备状态 ───");
        ESP_LOGI(TAG, "  设备: " DEVICE_ID);
        ESP_LOGI(TAG, "  固件: v1.1.0");
        ESP_LOGI(TAG, "  模型: %s", llm_get_provider_name());
        ESP_LOGI(TAG, "  飞书: %s", feishu_is_connected() ? "已连接" : "未配置");
        ESP_LOGI(TAG, "  FreeRTOS Tick: %lu", (unsigned long)xTaskGetTickCount());
        ESP_LOGI(TAG, "  Free Heap: %lu bytes", (unsigned long)esp_get_free_heap_size());
        ESP_LOGI(TAG, "  Min Free Heap: %lu bytes", (unsigned long)esp_get_minimum_free_heap_size());
        ESP_LOGI(TAG, "────────────────");
        
    } else {
        ESP_LOGW(TAG, "未知命令: %s", cmd_str);
    }
    
    cJSON_Delete(json);
}

/* ============ 任务入口 ============ */

void cmd_parser_task(void *pvParameters)
{
    ESP_LOGI(TAG, "命令解析任务启动");
    ESP_LOGI(TAG, "通过串口发送 JSON 命令，例如:");
    ESP_LOGI(TAG, "  {\"cmd\":\"blink\",\"pin\":2,\"times\":3}");
    ESP_LOGI(TAG, "  {\"cmd\":\"chat\",\"msg\":\"帮我开灯\"}");
    ESP_LOGI(TAG, "  {\"cmd\":\"setkey\",\"key\":\"sk-xxx\"}");
    
    uint8_t *buf = (uint8_t *)malloc(UART_BUF_SIZE);
    if (!buf) {
        ESP_LOGE(TAG, "内存分配失败");
        vTaskDelete(NULL);
        return;
    }
    
    while (1) {
        int len = uart_read_bytes(UART_PORT, buf, UART_BUF_SIZE - 1,
                                  pdMS_TO_TICKS(100));
        if (len > 0) {
            buf[len] = '\0';
            
            /* 去除尾部换行 */
            while (len > 0 && (buf[len-1] == '\n' || buf[len-1] == '\r')) {
                buf[--len] = '\0';
            }
            
            if (len > 0) {
                ESP_LOGD(TAG, "串口输入: %s", (char *)buf);
                process_json_command((char *)buf);
            }
        }
    }
    
    free(buf);
}
