/*
 * Open CLAW - LLM Client Implementation
 * 
 * 支持 OpenAI 兼容 API 的 Chat Completion
 * 包含 Function Calling 支持
 */

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "esp_http_client.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "cJSON.h"

#include "llm_client.h"
#include "openclaw_types.h"
#include "http_client.h"

static const char *TAG = "llm-client";

/* ============ 工具定义 ============ */

#define MAX_TOOLS 8

static llm_tool_t s_tools[MAX_TOOLS];
static int s_tool_count = 0;

/* 默认工具: GPIO 控制 */
static const llm_tool_t default_gpio_tools[] = {
    {
        .name = "gpio_set",
        .description = "设置 GPIO 引脚电平（开/关灯、继电器等）",
        .parameters_json = "{"
            "\"type\":\"object\","
            "\"properties\":{"
                "\"pin\":{\"type\":\"integer\",\"description\":\"GPIO引脚号\"},"
                "\"level\":{\"type\":\"integer\",\"enum\":[0,1],\"description\":\"0=LOW,1=HIGH\"}"
            "},"
            "\"required\":[\"pin\",\"level\"]"
        "}"
    },
    {
        .name = "gpio_blink",
        .description = "让 LED 闪烁指定次数",
        .parameters_json = "{"
            "\"type\":\"object\","
            "\"properties\":{"
                "\"pin\":{\"type\":\"integer\",\"description\":\"GPIO引脚号\"},"
                "\"times\":{\"type\":\"integer\",\"description\":\"闪烁次数\"},"
                "\"interval_ms\":{\"type\":\"integer\",\"description\":\"间隔毫秒\",\"default\":500}"
            "},"
            "\"required\":[\"pin\",\"times\"]"
        "}"
    },
    {
        .name = "gpio_read",
        .description = "读取 GPIO 引脚当前电平",
        .parameters_json = "{"
            "\"type\":\"object\","
            "\"properties\":{"
                "\"pin\":{\"type\":\"integer\",\"description\":\"GPIO引脚号\"}"
            "},"
            "\"required\":[\"pin\"]"
        "}"
    },
    {
        .name = "pwm_set",
        .description = "设置 PWM 输出（控制亮度、电机速度等）",
        .parameters_json = "{"
            "\"type\":\"object\","
            "\"properties\":{"
                "\"pin\":{\"type\":\"integer\",\"description\":\"GPIO引脚号\"},"
                "\"duty\":{\"type\":\"integer\",\"description\":\"占空比 0-255\"},"
                "\"freq_hz\":{\"type\":\"integer\",\"description\":\"频率Hz\",\"default\":1000}"
            "},"
            "\"required\":[\"pin\",\"duty\"]"
        "}"
    },
    {
        .name = "get_sensor",
        .description = "读取传感器数据（温度、湿度等）",
        .parameters_json = "{"
            "\"type\":\"object\","
            "\"properties\":{"
                "\"sensor\":{\"type\":\"string\",\"enum\":[\"temperature\",\"humidity\",\"distance\",\"light\"],\"description\":\"传感器类型\"}"
            "},"
            "\"required\":[\"sensor\"]"
        "}"
    }
};

/* ============ API Key 管理 (NVS) ============ */

static esp_err_t load_api_key(char *out_key, size_t max_len)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("openclaw", NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "无法打开 NVS: %s", esp_err_to_name(err));
        return err;
    }

    size_t len = max_len;
    err = nvs_get_str(nvs, "api_key", out_key, &len);
    nvs_close(nvs);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "未找到 API Key，请通过 MQTT 或串口配置");
    }
    return err;
}

/* ============ 构造请求 JSON ============ */

static cJSON *build_tools_json(void)
{
    cJSON *tools_arr = cJSON_CreateArray();
    for (int i = 0; i < s_tool_count; i++) {
        cJSON *tool = cJSON_CreateObject();
        
        cJSON_AddStringToObject(tool, "type", "function");
        
        cJSON *func = cJSON_CreateObject();
        cJSON_AddStringToObject(func, "name", s_tools[i].name);
        cJSON_AddStringToObject(func, "description", s_tools[i].description);
        
        /* 解析参数 JSON Schema */
        cJSON *params = cJSON_Parse(s_tools[i].parameters_json);
        if (params) {
            cJSON_AddItemToObject(func, "parameters", params);
        }
        
        cJSON_AddItemToObject(tool, "function", func);
        cJSON_AddItemToArray(tools_arr, tool);
    }
    return tools_arr;
}

static char *build_request_json(const char *user_msg, const char *system_prompt)
{
    cJSON *root = cJSON_CreateObject();
    
    /* model */
    cJSON_AddStringToObject(root, "model", CONFIG_OPENCLAW_LLM_MODEL);
    
    /* temperature */
    cJSON_AddRawToObject(root, "temperature", CONFIG_OPENCLAW_LLM_TEMPERATURE);
    
    /* max_tokens */
    cJSON_AddNumberToObject(root, "max_tokens", CONFIG_OPENCLAW_LLM_MAX_TOKENS);
    
    /* messages */
    cJSON *messages = cJSON_CreateArray();
    
    /* system message */
    if (system_prompt && strlen(system_prompt) > 0) {
        cJSON *sys_msg = cJSON_CreateObject();
        cJSON_AddStringToObject(sys_msg, "role", "system");
        cJSON_AddStringToObject(sys_msg, "content", system_prompt);
        cJSON_AddItemToArray(messages, sys_msg);
    }
    
    /* user message */
    cJSON *usr_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(usr_msg, "role", "user");
    cJSON_AddStringToObject(usr_msg, "content", user_msg);
    cJSON_AddItemToArray(messages, usr_msg);
    
    cJSON_AddItemToObject(root, "messages", messages);
    
    /* tools (if any) */
    if (s_tool_count > 0) {
        cJSON *tools = build_tools_json();
        cJSON_AddItemToObject(root, "tools", tools);
        cJSON_AddStringToObject(root, "tool_choice", "auto");
    }
    
    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    
    return json_str;
}

/* ============ 解析响应 ============ */

typedef struct {
    char content[1024];
    char tool_name[32];
    char tool_args[256];
    bool has_tool_call;
} llm_response_t;

static esp_err_t parse_response(const char *response_body, llm_response_t *out)
{
    memset(out, 0, sizeof(llm_response_t));
    
    cJSON *root = cJSON_Parse(response_body);
    if (!root) {
        ESP_LOGE(TAG, "JSON 解析失败");
        return ESP_FAIL;
    }
    
    cJSON *choices = cJSON_GetObjectItem(root, "choices");
    if (!choices || !cJSON_IsArray(choices) || cJSON_GetArraySize(choices) == 0) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    cJSON *choice = cJSON_GetArrayItem(choices, 0);
    cJSON *message = cJSON_GetObjectItem(choice, "message");
    
    /* 提取文本内容 */
    cJSON *content = cJSON_GetObjectItem(message, "content");
    if (content && cJSON_IsString(content)) {
        strncpy(out->content, content->valuestring, sizeof(out->content) - 1);
    }
    
    /* 提取工具调用 */
    cJSON *tool_calls = cJSON_GetObjectItem(message, "tool_calls");
    if (tool_calls && cJSON_IsArray(tool_calls)) {
        int n = cJSON_GetArraySize(tool_calls);
        if (n > 0) {
            out->has_tool_call = true;
            cJSON *tc = cJSON_GetArrayItem(tool_calls, 0);
            cJSON *func = cJSON_GetObjectItem(tc, "function");
            
            cJSON *name = cJSON_GetObjectItem(func, "name");
            if (name && cJSON_IsString(name)) {
                strncpy(out->tool_name, name->valuestring, sizeof(out->tool_name) - 1);
            }
            
            cJSON *args = cJSON_GetObjectItem(func, "arguments");
            if (args && cJSON_IsString(args)) {
                strncpy(out->tool_args, args->valuestring, sizeof(out->tool_args) - 1);
            }
        }
    }
    
    cJSON_Delete(root);
    return ESP_OK;
}

/* ============ 工具调用处理 ============ */

static void handle_tool_call(const llm_response_t *resp)
{
    ESP_LOGI(TAG, "🔧 工具调用: %s(%s)", resp->tool_name, resp->tool_args);
    
    cJSON *args = cJSON_Parse(resp->tool_args);
    if (!args) {
        ESP_LOGE(TAG, "工具参数 JSON 解析失败");
        return;
    }
    
    gpio_command_t gpio_cmd = {0};
    
    if (strcmp(resp->tool_name, "gpio_set") == 0) {
        gpio_cmd.type = GPIO_CMD_DIGITAL_WRITE;
        cJSON *pin = cJSON_GetObjectItem(args, "pin");
        cJSON *level = cJSON_GetObjectItem(args, "level");
        if (pin) gpio_cmd.pin = pin->valueint;
        if (level) gpio_cmd.value = level->valueint;
        
    } else if (strcmp(resp->tool_name, "gpio_blink") == 0) {
        gpio_cmd.type = GPIO_CMD_BLINK;
        cJSON *pin = cJSON_GetObjectItem(args, "pin");
        cJSON *times = cJSON_GetObjectItem(args, "times");
        cJSON *interval = cJSON_GetObjectItem(args, "interval_ms");
        if (pin) gpio_cmd.pin = pin->valueint;
        if (times) gpio_cmd.value = times->valueint;
        if (interval) gpio_cmd.duration_ms = interval->valueint;
        else gpio_cmd.duration_ms = 500;
        
    } else if (strcmp(resp->tool_name, "gpio_read") == 0) {
        gpio_cmd.type = GPIO_CMD_DIGITAL_READ;
        cJSON *pin = cJSON_GetObjectItem(args, "pin");
        if (pin) gpio_cmd.pin = pin->valueint;
        
    } else if (strcmp(resp->tool_name, "pwm_set") == 0) {
        gpio_cmd.type = GPIO_CMD_PWM_SET;
        cJSON *pin = cJSON_GetObjectItem(args, "pin");
        cJSON *duty = cJSON_GetObjectItem(args, "duty");
        cJSON *freq = cJSON_GetObjectItem(args, "freq_hz");
        if (pin) gpio_cmd.pin = pin->valueint;
        if (duty) gpio_cmd.value = duty->valueint;
        if (freq) gpio_cmd.duration_ms = freq->valueint;
        else gpio_cmd.duration_ms = 1000;
        
    } else if (strcmp(resp->tool_name, "get_sensor") == 0) {
        /* 传感器查询 → 通过 MQTT 上报或直接回复 */
        ESP_LOGI(TAG, "传感器查询: %s", resp->tool_args);
    }
    
    cJSON_Delete(args);
    
    /* 发送到 GPIO 命令队列 */
    if (gpio_cmd.type != 0) {
        if (xQueueSend(g_gpio_cmd_queue, &gpio_cmd, pdMS_TO_TICKS(1000)) != pdTRUE) {
            ESP_LOGE(TAG, "GPIO 命令队列已满");
        }
    }
}

/* ============ 核心 API 调用 ============ */

esp_err_t llm_chat(const char *user_msg, const char *system_prompt,
                   char *out_response, size_t max_len)
{
    char api_key[128] = {0};
    if (load_api_key(api_key, sizeof(api_key)) != ESP_OK) {
        ESP_LOGE(TAG, "✗ 未配置 API Key");
        return ESP_ERR_INVALID_STATE;
    }
    
    /* 构造请求体 */
    char *request_json = build_request_json(user_msg, system_prompt);
    if (!request_json) {
        return ESP_ERR_NO_MEM;
    }
    
    ESP_LOGI(TAG, "📤 发送 LLM 请求 (%d bytes)...", strlen(request_json));
    
    /* 构造 URL */
    char url[256];
    snprintf(url, sizeof(url), "%s/v1/chat/completions", CONFIG_OPENCLAW_LLM_ENDPOINT);
    
    /* 发送 HTTP 请求 */
    char *response_body = NULL;
    esp_err_t err = http_post_json(url, api_key, request_json, &response_body);
    
    free(request_json);
    
    if (err != ESP_OK || !response_body) {
        ESP_LOGE(TAG, "✗ LLM API 请求失败: %s", esp_err_to_name(err));
        if (response_body) free(response_body);
        return err;
    }
    
    ESP_LOGI(TAG, "📥 收到 LLM 响应 (%d bytes)", strlen(response_body));
    
    /* 解析响应 */
    llm_response_t resp;
    err = parse_response(response_body, &resp);
    free(response_body);
    
    if (err != ESP_OK) {
        return err;
    }
    
    /* 处理工具调用 */
    if (resp.has_tool_call) {
        handle_tool_call(&resp);
    }
    
    /* 输出文本内容 */
    if (out_response && strlen(resp.content) > 0) {
        strncpy(out_response, resp.content, max_len - 1);
        ESP_LOGI(TAG, "💬 LLM 回复: %s", resp.content);
    }
    
    return ESP_OK;
}

/* ============ 任务入口 ============ */

void llm_client_task(void *pvParameters)
{
    ESP_LOGI(TAG, "LLM Client 任务启动");
    
    /* 注册默认工具 */
    llm_register_tools(default_gpio_tools, 
                       sizeof(default_gpio_tools) / sizeof(default_gpio_tools[0]));
    ESP_LOGI(TAG, "✓ 已注册 %d 个工具", s_tool_count);
    
    llm_command_t cmd;
    char response[1024];
    
    while (1) {
        /* 等待命令 */
        if (xQueueReceive(g_llm_cmd_queue, &cmd, portMAX_DELAY) == pdTRUE) {
            ESP_LOGI(TAG, "📩 收到命令: type=%d, msg=%s", cmd.type, cmd.user_message);
            
            switch (cmd.type) {
                case LLM_CMD_CHAT:
                case LLM_CMD_FUNCTION: {
                    const char *sys = strlen(cmd.system_prompt) > 0 ? 
                                      cmd.system_prompt : 
                                      "你是一个嵌入式AI助手，代号 Open CLAW。你可以控制GPIO外设。"
                                      "当用户要求控制硬件时，使用工具函数。回复简洁，使用中文。";
                    
                    esp_err_t ret = llm_chat(cmd.user_message, sys, response, sizeof(response));
                    if (ret == ESP_OK && strlen(response) > 0) {
                        /* 将回复通过 MQTT 上报 */
                        mqtt_message_t mqtt_msg;
                        snprintf(mqtt_msg.topic, sizeof(mqtt_msg.topic),
                                 CONFIG_OPENCLAW_MQTT_TOPIC_STATUS, "device01");
                        strncpy(mqtt_msg.payload, response, sizeof(mqtt_msg.payload) - 1);
                        mqtt_msg.qos = 1;
                        xQueueSend(g_mqtt_cmd_queue, &mqtt_msg, pdMS_TO_TICKS(1000));
                    }
                    break;
                }
                case LLM_CMD_STATUS:
                    ESP_LOGI(TAG, "状态查询 (未实现)");
                    break;
            }
        }
    }
}

esp_err_t llm_register_tools(const llm_tool_t *tools, int count)
{
    int to_add = (count > MAX_TOOLS - s_tool_count) ? 
                 MAX_TOOLS - s_tool_count : count;
    
    for (int i = 0; i < to_add; i++) {
        s_tools[s_tool_count + i] = tools[i];
    }
    s_tool_count += to_add;
    
    return (to_add == count) ? ESP_OK : ESP_ERR_NO_MEM;
}
