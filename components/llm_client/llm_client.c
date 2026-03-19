/*
 * Open CLAW - LLM Client Implementation
 * 
 * 支持多模型供应商:
 * - OpenAI (GPT-4o / GPT-4 / o1 等)
 * - DeepSeek
 * - 通义千问 (Qwen)
 * - Anthropic Claude (Opus / Sonnet)
 * - 任意 OpenAI 兼容 API
 * 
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

/* ============ 多模型配置 ============ */

/* 预置模型供应商 */
typedef struct {
    llm_provider_t provider;
    const char *name;           /* 显示名称 */
    const char *endpoint;       /* 默认 API 地址 */
    const char *default_model;  /* 默认模型 */
} provider_info_t;

static const provider_info_t s_provider_table[] = {
    { LLM_PROVIDER_OPENAI,   "OpenAI",    "https://api.openai.com",           "gpt-4o-mini" },
    { LLM_PROVIDER_DEEPSEEK, "DeepSeek",  "https://api.deepseek.com",         "deepseek-chat" },
    { LLM_PROVIDER_QWEN,     "Qwen",      "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen-plus" },
    { LLM_PROVIDER_OPUS,     "Claude",    "https://api.anthropic.com",        "claude-opus-4-20250514" },
    { LLM_PROVIDER_CUSTOM,   "Custom",    "",                                  "" },
};

#define NUM_PROVIDERS (sizeof(s_provider_table) / sizeof(s_provider_table[0]))

/* 当前活跃配置 */
static llm_config_t s_llm_config = {
    .provider = LLM_PROVIDER_OPENAI,
    .endpoint = "https://api.openai.com",
    .model = "gpt-4o-mini",
    .temperature = 0.3f,
    .max_tokens = 512,
};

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

    /* 按供应商读取对应的 Key */
    const char *key_name;
    switch (s_llm_config.provider) {
        case LLM_PROVIDER_DEEPSEEK: key_name = "deepseek_key"; break;
        case LLM_PROVIDER_QWEN:     key_name = "qwen_key";     break;
        case LLM_PROVIDER_OPUS:     key_name = "opus_key";     break;
        case LLM_PROVIDER_CUSTOM:   key_name = "custom_key";   break;
        default:                    key_name = "api_key";       break;
    }
    
    size_t len = max_len;
    err = nvs_get_str(nvs, key_name, out_key, &len);
    
    /* 如果供应商特定 key 不存在，尝试通用 key */
    if (err != ESP_OK && strcmp(key_name, "api_key") != 0) {
        len = max_len;
        err = nvs_get_str(nvs, "api_key", out_key, &len);
    }
    
    nvs_close(nvs);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "未找到 API Key (%s)，请通过串口配置", key_name);
    }
    return err;
}

static esp_err_t save_api_key_for_provider(const char *key, llm_provider_t provider)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("openclaw", NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    
    const char *key_name;
    switch (provider) {
        case LLM_PROVIDER_DEEPSEEK: key_name = "deepseek_key"; break;
        case LLM_PROVIDER_QWEN:     key_name = "qwen_key";     break;
        case LLM_PROVIDER_OPUS:     key_name = "opus_key";     break;
        case LLM_PROVIDER_CUSTOM:   key_name = "custom_key";   break;
        default:                    key_name = "api_key";       break;
    }
    
    err = nvs_set_str(nvs, key_name, key);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    
    return err;
}

/* ============ 模型切换 API ============ */

esp_err_t llm_set_provider(llm_provider_t provider)
{
    for (int i = 0; i < NUM_PROVIDERS; i++) {
        if (s_provider_table[i].provider == provider) {
            s_llm_config.provider = provider;
            /* 如果 endpoint 为空或自定义，不覆盖 */
            if (provider != LLM_PROVIDER_CUSTOM) {
                strncpy(s_llm_config.endpoint, s_provider_table[i].endpoint,
                        sizeof(s_llm_config.endpoint) - 1);
            }
            if (strlen(s_llm_config.model) == 0 || provider != LLM_PROVIDER_CUSTOM) {
                strncpy(s_llm_config.model, s_provider_table[i].default_model,
                        sizeof(s_llm_config.model) - 1);
            }
            ESP_LOGI(TAG, "✓ 切换到模型: %s (%s)", 
                     s_provider_table[i].name, s_llm_config.model);
            return ESP_OK;
        }
    }
    ESP_LOGE(TAG, "未知供应商: %d", provider);
    return ESP_ERR_INVALID_ARG;
}

esp_err_t llm_set_custom_endpoint(const char *endpoint, const char *model)
{
    if (endpoint) {
        strncpy(s_llm_config.endpoint, endpoint, sizeof(s_llm_config.endpoint) - 1);
    }
    if (model) {
        strncpy(s_llm_config.model, model, sizeof(s_llm_config.model) - 1);
    }
    s_llm_config.provider = LLM_PROVIDER_CUSTOM;
    ESP_LOGI(TAG, "✓ 自定义 API: %s, model=%s", 
             s_llm_config.endpoint, s_llm_config.model);
    return ESP_OK;
}

const char *llm_get_provider_name(void)
{
    for (int i = 0; i < NUM_PROVIDERS; i++) {
        if (s_provider_table[i].provider == s_llm_config.provider) {
            return s_provider_table[i].name;
        }
    }
    return "Unknown";
}

/* ============ 构造请求 JSON (OpenAI 兼容格式) ============ */

static cJSON *build_tools_json(void)
{
    cJSON *tools_arr = cJSON_CreateArray();
    for (int i = 0; i < s_tool_count; i++) {
        cJSON *tool = cJSON_CreateObject();
        
        cJSON_AddStringToObject(tool, "type", "function");
        
        cJSON *func = cJSON_CreateObject();
        cJSON_AddStringToObject(func, "name", s_tools[i].name);
        cJSON_AddStringToObject(func, "description", s_tools[i].description);
        
        cJSON *params = cJSON_Parse(s_tools[i].parameters_json);
        if (params) {
            cJSON_AddItemToObject(func, "parameters", params);
        }
        
        cJSON_AddItemToObject(tool, "function", func);
        cJSON_AddItemToArray(tools_arr, tool);
    }
    return tools_arr;
}

/**
 * 构造 OpenAI 兼容格式的请求
 * 用于: OpenAI, DeepSeek, Qwen, Custom
 */
static char *build_openai_request(const char *user_msg, const char *system_prompt)
{
    cJSON *root = cJSON_CreateObject();
    
    cJSON_AddStringToObject(root, "model", s_llm_config.model);
    
    char temp_str[16];
    snprintf(temp_str, sizeof(temp_str), "%.1f", s_llm_config.temperature);
    cJSON_AddRawToObject(root, "temperature", temp_str);
    
    cJSON_AddNumberToObject(root, "max_tokens", s_llm_config.max_tokens);
    
    cJSON *messages = cJSON_CreateArray();
    
    if (system_prompt && strlen(system_prompt) > 0) {
        cJSON *sys_msg = cJSON_CreateObject();
        cJSON_AddStringToObject(sys_msg, "role", "system");
        cJSON_AddStringToObject(sys_msg, "content", system_prompt);
        cJSON_AddItemToArray(messages, sys_msg);
    }
    
    cJSON *usr_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(usr_msg, "role", "user");
    cJSON_AddStringToObject(usr_msg, "content", user_msg);
    cJSON_AddItemToArray(messages, usr_msg);
    
    cJSON_AddItemToObject(root, "messages", messages);
    
    if (s_tool_count > 0) {
        cJSON *tools = build_tools_json();
        cJSON_AddItemToObject(root, "tools", tools);
        cJSON_AddStringToObject(root, "tool_choice", "auto");
    }
    
    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    
    return json_str;
}

/**
 * 构造 Anthropic Claude 格式的请求
 * POST /v1/messages
 */
static char *build_anthropic_request(const char *user_msg, const char *system_prompt)
{
    cJSON *root = cJSON_CreateObject();
    
    cJSON_AddStringToObject(root, "model", s_llm_config.model);
    cJSON_AddNumberToObject(root, "max_tokens", s_llm_config.max_tokens);
    
    if (system_prompt && strlen(system_prompt) > 0) {
        cJSON_AddStringToObject(root, "system", system_prompt);
    }
    
    cJSON *messages = cJSON_CreateArray();
    cJSON *usr_msg = cJSON_CreateObject();
    cJSON_AddStringToObject(usr_msg, "role", "user");
    cJSON_AddStringToObject(usr_msg, "content", user_msg);
    cJSON_AddItemToArray(messages, usr_msg);
    cJSON_AddItemToObject(root, "messages", messages);
    
    /* Anthropic 工具格式 */
    if (s_tool_count > 0) {
        cJSON *tools_arr = cJSON_CreateArray();
        for (int i = 0; i < s_tool_count; i++) {
            cJSON *tool = cJSON_CreateObject();
            cJSON_AddStringToObject(tool, "name", s_tools[i].name);
            cJSON_AddStringToObject(tool, "description", s_tools[i].description);
            cJSON *params = cJSON_Parse(s_tools[i].parameters_json);
            if (params) {
                cJSON_AddItemToObject(tool, "input_schema", params);
            }
            cJSON_AddItemToArray(tools_arr, tool);
        }
        cJSON_AddItemToObject(root, "tools", tools_arr);
    }
    
    char *json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    
    return json_str;
}

/* ============ 响应解析 ============ */

typedef struct {
    char content[1024];
    char tool_name[32];
    char tool_args[256];
    bool has_tool_call;
} llm_response_t;

/**
 * 解析 OpenAI 兼容格式响应
 */
static esp_err_t parse_openai_response(const char *response_body, llm_response_t *out)
{
    memset(out, 0, sizeof(llm_response_t));
    
    cJSON *root = cJSON_Parse(response_body);
    if (!root) {
        ESP_LOGE(TAG, "JSON 解析失败");
        return ESP_FAIL;
    }
    
    cJSON *choices = cJSON_GetObjectItem(root, "choices");
    if (!choices || !cJSON_IsArray(choices) || cJSON_GetArraySize(choices) == 0) {
        /* 检查是否有错误 */
        cJSON *error = cJSON_GetObjectItem(root, "error");
        if (error) {
            cJSON *msg = cJSON_GetObjectItem(error, "message");
            ESP_LOGE(TAG, "API 错误: %s", msg ? msg->valuestring : "unknown");
        }
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    cJSON *choice = cJSON_GetArrayItem(choices, 0);
    cJSON *message = cJSON_GetObjectItem(choice, "message");
    
    cJSON *content = cJSON_GetObjectItem(message, "content");
    if (content && cJSON_IsString(content)) {
        strncpy(out->content, content->valuestring, sizeof(out->content) - 1);
    }
    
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

/**
 * 解析 Anthropic 格式响应
 * {
 *   "content": [{"type":"text","text":"..."}, {"type":"tool_use","name":"...","input":{...}}],
 *   "stop_reason": "end_turn" | "tool_use"
 * }
 */
static esp_err_t parse_anthropic_response(const char *response_body, llm_response_t *out)
{
    memset(out, 0, sizeof(llm_response_t));
    
    cJSON *root = cJSON_Parse(response_body);
    if (!root) return ESP_FAIL;
    
    /* 检查错误 */
    cJSON *error = cJSON_GetObjectItem(root, "error");
    if (error) {
        cJSON *msg = cJSON_GetObjectItem(error, "message");
        ESP_LOGE(TAG, "Anthropic API 错误: %s", msg ? msg->valuestring : "unknown");
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    cJSON *content_arr = cJSON_GetObjectItem(root, "content");
    if (!content_arr || !cJSON_IsArray(content_arr)) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    int n = cJSON_GetArraySize(content_arr);
    for (int i = 0; i < n; i++) {
        cJSON *item = cJSON_GetArrayItem(content_arr, i);
        cJSON *type = cJSON_GetObjectItem(item, "type");
        
        if (type && cJSON_IsString(type)) {
            if (strcmp(type->valuestring, "text") == 0) {
                cJSON *text = cJSON_GetObjectItem(item, "text");
                if (text && cJSON_IsString(text)) {
                    /* 拼接多个文本块 */
                    size_t cur_len = strlen(out->content);
                    if (cur_len == 0) {
                        strncpy(out->content, text->valuestring, sizeof(out->content) - 1);
                    } else if (cur_len < sizeof(out->content) - 2) {
                        strncat(out->content, "\n", sizeof(out->content) - cur_len - 1);
                        strncat(out->content, text->valuestring, sizeof(out->content) - strlen(out->content) - 1);
                    }
                }
            } else if (strcmp(type->valuestring, "tool_use") == 0) {
                out->has_tool_call = true;
                cJSON *name = cJSON_GetObjectItem(item, "name");
                cJSON *input = cJSON_GetObjectItem(item, "input");
                if (name && cJSON_IsString(name)) {
                    strncpy(out->tool_name, name->valuestring, sizeof(out->tool_name) - 1);
                }
                if (input) {
                    char *input_str = cJSON_PrintUnformatted(input);
                    if (input_str) {
                        strncpy(out->tool_args, input_str, sizeof(out->tool_args) - 1);
                        free(input_str);
                    }
                }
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
        ESP_LOGI(TAG, "传感器查询: %s", resp->tool_args);
    }
    
    cJSON_Delete(args);
    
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
    
    /* 判断是否 Anthropic 格式 */
    bool is_anthropic = (s_llm_config.provider == LLM_PROVIDER_OPUS);
    
    /* 构造请求体 */
    char *request_json;
    if (is_anthropic) {
        request_json = build_anthropic_request(user_msg, system_prompt);
    } else {
        request_json = build_openai_request(user_msg, system_prompt);
    }
    
    if (!request_json) {
        return ESP_ERR_NO_MEM;
    }
    
    ESP_LOGI(TAG, "📤 LLM 请求 [%s/%s] (%d bytes)...", 
             llm_get_provider_name(), s_llm_config.model, strlen(request_json));
    
    /* 构造 URL */
    char url[256];
    if (is_anthropic) {
        snprintf(url, sizeof(url), "%s/v1/messages", s_llm_config.endpoint);
    } else {
        snprintf(url, sizeof(url), "%s/v1/chat/completions", s_llm_config.endpoint);
    }
    
    /* 发送 HTTP 请求 */
    char *response_body = NULL;
    
    if (is_anthropic) {
        /* Anthropic 使用 x-api-key header 而非 Bearer token */
        esp_http_client_config_t config = {
            .url = url,
            .timeout_ms = 30000,
            .buffer_size = 4096,
            .crt_bundle_attach = esp_crt_bundle_attach,
        };
        
        /* 使用自定义 HTTP 处理来设置 x-api-key */
        esp_http_client_handle_t client = esp_http_client_init(&config);
        if (client) {
            esp_http_client_set_method(client, HTTP_METHOD_POST);
            esp_http_client_set_header(client, "Content-Type", "application/json");
            esp_http_client_set_header(client, "x-api-key", api_key);
            esp_http_client_set_header(client, "anthropic-version", "2023-06-01");
            esp_http_client_set_post_field(client, request_json, strlen(request_json));
            
            esp_err_t http_err = esp_http_client_perform(client);
            int status = esp_http_client_get_status_code(client);
            
            if (http_err == ESP_OK && status >= 200 && status < 300) {
                int content_len = esp_http_client_get_content_length(client);
                if (content_len <= 0) content_len = 4096;
                response_body = malloc(content_len + 1);
                if (response_body) {
                    int read = esp_http_client_read(client, response_body, content_len);
                    response_body[read >= 0 ? read : 0] = '\0';
                }
            }
            esp_http_client_cleanup(client);
        }
    } else {
        /* OpenAI 兼容格式 */
        esp_err_t err = http_post_json(url, api_key, request_json, &response_body);
        if (err != ESP_OK) {
            free(request_json);
            return err;
        }
    }
    
    free(request_json);
    
    if (!response_body) {
        ESP_LOGE(TAG, "✗ LLM API 请求失败");
        return ESP_FAIL;
    }
    
    ESP_LOGI(TAG, "📥 收到 LLM 响应 (%d bytes)", strlen(response_body));
    
    /* 解析响应 */
    llm_response_t resp;
    esp_err_t err;
    
    if (is_anthropic) {
        err = parse_anthropic_response(response_body, &resp);
    } else {
        err = parse_openai_response(response_body, &resp);
    }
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
    
    /* 从 menuconfig 加载默认配置 */
    strncpy(s_llm_config.endpoint, CONFIG_OPENCLAW_LLM_ENDPOINT,
            sizeof(s_llm_config.endpoint) - 1);
    strncpy(s_llm_config.model, CONFIG_OPENCLAW_LLM_MODEL,
            sizeof(s_llm_config.model) - 1);
    s_llm_config.max_tokens = CONFIG_OPENCLAW_LLM_MAX_TOKENS;
    
    ESP_LOGI(TAG, "✓ 默认模型: %s @ %s", s_llm_config.model, s_llm_config.endpoint);
    
    llm_command_t cmd;
    char response[1024];
    
    while (1) {
        if (xQueueReceive(g_llm_cmd_queue, &cmd, portMAX_DELAY) == pdTRUE) {
            ESP_LOGI(TAG, "📩 收到命令: type=%d, msg=%.50s...", cmd.type, cmd.user_message);
            
            switch (cmd.type) {
                case LLM_CMD_CHAT:
                case LLM_CMD_FUNCTION: {
                    const char *sys = strlen(cmd.system_prompt) > 0 ? 
                                      cmd.system_prompt : 
                                      "你是一个嵌入式AI助手，代号 Open CLAW。你可以控制GPIO外设。"
                                      "当用户要求控制硬件时，使用工具函数。回复简洁，使用中文。";
                    
                    esp_err_t ret = llm_chat(cmd.user_message, sys, response, sizeof(response));
                    if (ret == ESP_OK && strlen(response) > 0) {
                        /* 通过 MQTT 上报 */
                        mqtt_message_t mqtt_msg;
                        snprintf(mqtt_msg.topic, sizeof(mqtt_msg.topic),
                                 CONFIG_OPENCLAW_MQTT_TOPIC_STATUS, "device01");
                        strncpy(mqtt_msg.payload, response, sizeof(mqtt_msg.payload) - 1);
                        mqtt_msg.qos = 1;
                        xQueueSend(g_mqtt_cmd_queue, &mqtt_msg, pdMS_TO_TICKS(1000));
                        
                        /* 通过飞书回复 */
                        if (g_feishu_reply_queue) {
                            feishu_msg_t feishu_reply;
                            strncpy(feishu_reply.content, response, 
                                    sizeof(feishu_reply.content) - 1);
                            xQueueSend(g_feishu_reply_queue, &feishu_reply, 
                                       pdMS_TO_TICKS(1000));
                        }
                    }
                    break;
                }
                case LLM_CMD_SWITCH_MODEL: {
                    /* 模型切换命令 */
                    ESP_LOGI(TAG, "切换模型: %s", cmd.user_message);
                    /* user_message 格式: "provider:model" 或 "provider" */
                    char *colon = strchr(cmd.user_message, ':');
                    if (colon) {
                        *colon = '\0';
                        llm_provider_t prov = atoi(cmd.user_message);
                        llm_set_provider(prov);
                        /* 设置自定义 model name */
                        strncpy(s_llm_config.model, colon + 1, 
                                sizeof(s_llm_config.model) - 1);
                    } else {
                        llm_provider_t prov = atoi(cmd.user_message);
                        llm_set_provider(prov);
                    }
                    break;
                }
                case LLM_CMD_SET_ENDPOINT: {
                    /* 设置自定义 API 地址 */
                    char *sep = strchr(cmd.user_message, '|');
                    if (sep) {
                        *sep = '\0';
                        llm_set_custom_endpoint(cmd.user_message, sep + 1);
                    } else {
                        llm_set_custom_endpoint(cmd.user_message, NULL);
                    }
                    break;
                }
                case LLM_CMD_STATUS: {
                    /* 状态回复 */
                    char status_buf[256];
                    snprintf(status_buf, sizeof(status_buf),
                             "模型: %s\n供应商: %s\nEndpoint: %s\n工具数: %d",
                             s_llm_config.model,
                             llm_get_provider_name(),
                             s_llm_config.endpoint,
                             s_tool_count);
                    ESP_LOGI(TAG, "📊 %s", status_buf);
                    break;
                }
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
