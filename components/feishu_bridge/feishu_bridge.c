/*
 * Open CLAW - Feishu Bridge Implementation
 * 
 * 飞书 Bot 集成:
 * 1. 获取 tenant_access_token
 * 2. 接收飞书 Webhook 事件 (通过 HTTP Server)
 * 3. 解析消息 → LLM 解析 → GPIO 控制
 * 4. 发送回复到飞书
 * 
 * 消息流程:
 *   飞书用户 → 飞书服务器 → (Webhook) → ESP32 HTTP Server
 *   → feishu_bridge_task 解析 → g_llm_cmd_queue
 *   → llm_client 调用 LLM API → function_call → g_gpio_cmd_queue
 *   → GPIO 控制 + feishu_send_message 回复用户
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_tls.h"
#include "cJSON.h"
#include "nvs_flash.h"
#include "nvs.h"

#include "feishu_bridge.h"
#include "openclaw_types.h"
#include "http_client.h"

static const char *TAG = "feishu-bridge";

/* ============ 飞书 Token 管理 ============ */

static char s_tenant_token[256] = {0};
static uint32_t s_token_expire_time = 0;  /* 简化: 用 tick 记录 */
static bool s_feishu_connected = false;

/**
 * 获取 tenant_access_token
 * POST https://open.feishu.cn/open-apis/auth/v3/tenant_access_token/internal
 */
static esp_err_t feishu_get_tenant_token(void)
{
    char app_id[64] = {0};
    char app_secret[128] = {0};
    
    /* 从 NVS 读取飞书凭证 */
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("openclaw", NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "无法打开 NVS 存储飞书配置");
        return err;
    }
    
    size_t len = sizeof(app_id);
    nvs_get_str(nvs, "feishu_app_id", app_id, &len);
    len = sizeof(app_secret);
    nvs_get_str(nvs, "feishu_app_secret", app_secret, &len);
    nvs_close(nvs);
    
    if (strlen(app_id) == 0 || strlen(app_secret) == 0) {
        ESP_LOGW(TAG, "飞书凭证未配置，跳过认证");
        return ESP_ERR_INVALID_STATE;
    }
    
    /* 构造请求 JSON */
    cJSON *req_json = cJSON_CreateObject();
    cJSON_AddStringToObject(req_json, "app_id", app_id);
    cJSON_AddStringToObject(req_json, "app_secret", app_secret);
    char *req_str = cJSON_PrintUnformatted(req_json);
    cJSON_Delete(req_json);
    
    /* 发送请求 */
    char *resp_body = NULL;
    err = http_post_json(
        "https://open.feishu.cn/open-apis/auth/v3/tenant_access_token/internal",
        NULL, req_str, &resp_body);
    free(req_str);
    
    if (err != ESP_OK || !resp_body) {
        ESP_LOGE(TAG, "✗ 飞书认证请求失败");
        return ESP_FAIL;
    }
    
    /* 解析响应 */
    cJSON *resp_json = cJSON_Parse(resp_body);
    free(resp_body);
    
    if (!resp_json) return ESP_FAIL;
    
    cJSON *code = cJSON_GetObjectItem(resp_json, "code");
    cJSON *token = cJSON_GetObjectItem(resp_json, "tenant_access_token");
    cJSON *expire = cJSON_GetObjectItem(resp_json, "expire");
    
    if (code && cJSON_IsNumber(code) && code->valueint == 0 &&
        token && cJSON_IsString(token)) {
        strncpy(s_tenant_token, token->valuestring, sizeof(s_tenant_token) - 1);
        s_token_expire_time = (uint32_t)xTaskGetTickCount() + 
                              pdMS_TO_TICKS((expire ? expire->valueint : 7200) * 1000);
        s_feishu_connected = true;
        ESP_LOGI(TAG, "✓ 飞书认证成功 (token 有效期 %ds)", 
                 expire ? expire->valueint : 7200);
        cJSON_Delete(resp_json);
        return ESP_OK;
    }
    
    cJSON_Delete(resp_json);
    ESP_LOGE(TAG, "✗ 飞书认证失败");
    return ESP_FAIL;
}

/**
 * 检查 token 是否过期，自动刷新
 */
static esp_err_t feishu_ensure_token(void)
{
    if (strlen(s_tenant_token) == 0 ||
        (uint32_t)xTaskGetTickCount() > s_token_expire_time - pdMS_TO_TICKS(60000)) {
        return feishu_get_tenant_token();
    }
    return ESP_OK;
}

/* ============ 飞书消息发送 ============ */

esp_err_t feishu_send_message(const char *receive_id,
                               const char *receive_id_type,
                               const char *message_text)
{
    if (feishu_ensure_token() != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    
    /* 构造请求 JSON */
    cJSON *req_json = cJSON_CreateObject();
    cJSON_AddStringToObject(req_json, "receive_id", receive_id);
    
    cJSON *content = cJSON_CreateObject();
    cJSON_AddStringToObject(content, "text", message_text);
    char *content_str = cJSON_PrintUnformatted(content);
    cJSON_Delete(content);
    
    cJSON_AddStringToObject(req_json, "content", content_str);
    cJSON_AddStringToObject(req_json, "msg_type", "text");
    free(content_str);
    
    char *req_str = cJSON_PrintUnformatted(req_json);
    cJSON_Delete(req_json);
    
    /* 构造 URL */
    char url[256];
    snprintf(url, sizeof(url),
             "https://open.feishu.cn/open-apis/im/v1/messages?receive_id_type=%s",
             receive_id_type ? receive_id_type : "open_id");
    
    /* 发送请求 (手动添加 tenant_access_token header) */
    esp_http_client_config_t config = {
        .url = url,
        .timeout_ms = 15000,
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        free(req_str);
        return ESP_FAIL;
    }
    
    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_header(client, "Content-Type", "application/json; charset=utf-8");
    
    char auth_header[320];
    snprintf(auth_header, sizeof(auth_header), "Bearer %s", s_tenant_token);
    esp_http_client_set_header(client, "Authorization", auth_header);
    
    esp_http_client_set_post_field(client, req_str, strlen(req_str));
    
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    free(req_str);
    
    if (err == ESP_OK && status >= 200 && status < 300) {
        ESP_LOGI(TAG, "📤 飞书消息已发送 → %s", receive_id);
        return ESP_OK;
    } else {
        ESP_LOGE(TAG, "✗ 飞书消息发送失败 (HTTP %d)", status);
        return ESP_FAIL;
    }
}

/* ============ 飞书消息处理 ============ */

/**
 * 处理从飞书收到的消息
 * 解析消息内容 → 转发到 LLM 队列
 */
static void handle_feishu_message(const char *open_id, const char *message_text)
{
    ESP_LOGI(TAG, "📩 飞书消息 [%s]: %s", open_id, message_text);
    
    /* 将消息转发到 LLM 队列 */
    llm_command_t llm_cmd = { .type = LLM_CMD_CHAT };
    strncpy(llm_cmd.user_message, message_text,
            sizeof(llm_cmd.user_message) - 1);
    
    /* 自定义 system prompt: 告诉 LLM 通过飞书控制设备 */
    snprintf(llm_cmd.system_prompt, sizeof(llm_cmd.system_prompt),
             "你是一个嵌入式AI助手，代号 Open CLAW。你可以控制GPIO外设。"
             "当用户要求控制硬件时，使用工具函数。回复简洁，使用中文。"
             "当前用户通过飞书远程控制设备，open_id=%s", open_id);
    
    /* 将 open_id 暂存到 user_message 末尾 (通过特殊标记) */
    /* 注意: 实际生产中应该用单独的字段存储，这里简化处理 */
    
    /* 设置来源标记，在 LLM 回复后用于路由回复到飞书 */
    if (g_feishu_cmd_queue) {
        feishu_msg_t feishu_msg = {0};
        strncpy(feishu_msg.open_id, open_id, sizeof(feishu_msg.open_id) - 1);
        strncpy(feishu_msg.content, message_text, sizeof(feishu_msg.content) - 1);
        xQueueSend(g_feishu_cmd_queue, &feishu_msg, pdMS_TO_TICKS(500));
    }
    
    xQueueSend(g_llm_cmd_queue, &llm_cmd, pdMS_TO_TICKS(1000));
}

/**
 * 解析飞书 Webhook 事件 JSON
 * 
 * 飞书事件格式 (v2.0):
 * {
 *   "schema": "2.0",
 *   "header": {
 *     "event_id": "xxx",
 *     "token": "xxx",
 *     "create_time": "xxx",
 *     "event_type": "im.message.receive_v1",
 *     "app_id": "xxx"
 *   },
 *   "event": {
 *     "message": {
 *       "message_id": "xxx",
 *       "chat_id": "xxx",
 *       "message_type": "text",
 *       "content": "{\"text\":\"你好\"}",
 *       "sender": {
 *         "sender_id": { "open_id": "ou_xxx" }
 *       }
 *     }
 *   }
 * }
 */
esp_err_t feishu_parse_event(const char *json_str)
{
    cJSON *root = cJSON_Parse(json_str);
    if (!root) return ESP_FAIL;
    
    /* 检查是否是 URL 验证请求 */
    cJSON *type = cJSON_GetObjectItem(root, "type");
    if (type && cJSON_IsString(type) && strcmp(type->valuestring, "url_verification") == 0) {
        /* URL 验证 — 返回 challenge */
        cJSON_Delete(root);
        return ESP_ERR_NOT_FINISHED;  /* 特殊返回值表示需要回复 challenge */
    }
    
    /* 解析事件 */
    cJSON *header = cJSON_GetObjectItem(root, "header");
    cJSON *event = cJSON_GetObjectItem(root, "event");
    
    if (!header || !event) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    cJSON *event_type = cJSON_GetObjectItem(header, "event_type");
    if (!event_type || !cJSON_IsString(event_type)) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    /* 只处理消息事件 */
    if (strcmp(event_type->valuestring, "im.message.receive_v1") != 0) {
        ESP_LOGD(TAG, "忽略非消息事件: %s", event_type->valuestring);
        cJSON_Delete(root);
        return ESP_OK;
    }
    
    /* 提取消息内容 */
    cJSON *message = cJSON_GetObjectItem(event, "message");
    if (!message) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    cJSON *msg_type = cJSON_GetObjectItem(message, "message_type");
    cJSON *content = cJSON_GetObjectItem(message, "content");
    cJSON *sender = cJSON_GetObjectItem(event, "sender");
    
    /* 只处理文本消息 */
    if (!msg_type || !cJSON_IsString(msg_type) ||
        strcmp(msg_type->valuestring, "text") != 0) {
        ESP_LOGD(TAG, "忽略非文本消息类型: %s", 
                 msg_type ? msg_type->valuestring : "null");
        cJSON_Delete(root);
        return ESP_OK;
    }
    
    if (!content || !cJSON_IsString(content)) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    /* 解析 content 中的文本 */
    cJSON *content_json = cJSON_Parse(content->valuestring);
    if (!content_json) {
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    cJSON *text = cJSON_GetObjectItem(content_json, "text");
    if (!text || !cJSON_IsString(text)) {
        cJSON_Delete(content_json);
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    
    /* 提取 open_id */
    char open_id[64] = "unknown";
    if (sender) {
        cJSON *sender_id = cJSON_GetObjectItem(sender, "sender_id");
        if (sender_id) {
            cJSON *oid = cJSON_GetObjectItem(sender_id, "open_id");
            if (oid && cJSON_IsString(oid)) {
                strncpy(open_id, oid->valuestring, sizeof(open_id) - 1);
            }
        }
    }
    
    /* 处理消息 */
    handle_feishu_message(open_id, text->valuestring);
    
    cJSON_Delete(content_json);
    cJSON_Delete(root);
    return ESP_OK;
}

/* ============ HTTP Server (接收飞书 Webhook) ============ */

#include "esp_http_server.h"

static httpd_handle_t s_http_server = NULL;

/**
 * GET /health — 健康检查
 */
static esp_err_t health_handler(httpd_req_t *req)
{
    const char *resp = "{\"status\":\"ok\",\"device\":\"openclaw\"}";
    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp, strlen(resp));
    return ESP_OK;
}

/**
 * POST /feishu/webhook — 飞书事件回调
 */
static esp_err_t feishu_webhook_handler(httpd_req_t *req)
{
    /* 读取请求体 */
    char buf[2048];
    int total_len = req->content_len;
    int received = 0;
    
    while (received < total_len) {
        int ret = httpd_req_recv(req, buf + received,
                                 total_len - received > sizeof(buf) - received - 1 ?
                                 sizeof(buf) - received - 1 : total_len - received);
        if (ret <= 0) {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) continue;
            httpd_resp_send_500(req);
            return ESP_FAIL;
        }
        received += ret;
    }
    buf[received] = '\0';
    
    ESP_LOGI(TAG, "📥 收到飞书 Webhook: %d bytes", received);
    
    /* 解析事件 */
    esp_err_t err = feishu_parse_event(buf);
    
    if (err == ESP_ERR_NOT_FINISHED) {
        /* URL 验证: 返回 challenge */
        cJSON *root = cJSON_Parse(buf);
        cJSON *challenge = cJSON_GetObjectItem(root, "challenge");
        if (challenge && cJSON_IsString(challenge)) {
            cJSON *resp_json = cJSON_CreateObject();
            cJSON_AddStringToObject(resp_json, "challenge", challenge->valuestring);
            cJSON_AddNumberToObject(resp_json, "code", 0);
            char *resp_str = cJSON_PrintUnformatted(resp_json);
            cJSON_Delete(resp_json);
            
            httpd_resp_set_type(req, "application/json");
            httpd_resp_send(req, resp_str, strlen(resp_str));
            free(resp_str);
            ESP_LOGI(TAG, "✓ 飞书 URL 验证已回复");
        }
        cJSON_Delete(root);
    } else {
        /* 普通事件: 返回空响应 */
        httpd_resp_send(req, "{}", 2);
    }
    
    return ESP_OK;
}

/**
 * 启动 HTTP Server
 */
static esp_err_t start_http_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_uri_handlers = 8;
    config.stack_size = 8192;
    
    if (httpd_start(&s_http_server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "✗ HTTP Server 启动失败");
        return ESP_FAIL;
    }
    
    /* 注册 URI 处理器 */
    httpd_uri_t health_uri = {
        .uri = "/health",
        .method = HTTP_GET,
        .handler = health_handler,
        .user_ctx = NULL,
    };
    httpd_register_uri_handler(s_http_server, &health_uri);
    
    httpd_uri_t webhook_uri = {
        .uri = "/feishu/webhook",
        .method = HTTP_POST,
        .handler = feishu_webhook_handler,
        .user_ctx = NULL,
    };
    httpd_register_uri_handler(s_http_server, &webhook_uri);
    
    ESP_LOGI(TAG, "✓ HTTP Server 已启动 (port %d)", config.server_port);
    ESP_LOGI(TAG, "  飞书 Webhook URL: http://<ESP32_IP>/feishu/webhook");
    
    return ESP_OK;
}

/* ============ 飞书回复消息处理 ============ */

/**
 * 从 LLM 回复中提取飞书用户 ID 并发送回复
 * 简化方案: 维护一个最近消息的 open_id 映射
 */
#define MAX_PENDING_USERS 8

typedef struct {
    char open_id[64];
    uint32_t timestamp;
} pending_user_t;

static pending_user_t s_pending_users[MAX_PENDING_USERS];
static int s_pending_count = 0;
static SemaphoreHandle_t s_pending_mutex = NULL;

void feishu_register_pending_user(const char *open_id)
{
    if (!s_pending_mutex) return;
    
    xSemaphoreTake(s_pending_mutex, portMAX_DELAY);
    
    /* 查找是否已存在 */
    for (int i = 0; i < s_pending_count; i++) {
        if (strcmp(s_pending_users[i].open_id, open_id) == 0) {
            s_pending_users[i].timestamp = (uint32_t)xTaskGetTickCount();
            xSemaphoreGive(s_pending_mutex);
            return;
        }
    }
    
    /* 添加新用户 */
    if (s_pending_count < MAX_PENDING_USERS) {
        strncpy(s_pending_users[s_pending_count].open_id, open_id,
                sizeof(s_pending_users[s_pending_count].open_id) - 1);
        s_pending_users[s_pending_count].timestamp = (uint32_t)xTaskGetTickCount();
        s_pending_count++;
    } else {
        /* 覆盖最旧的 */
        int oldest = 0;
        for (int i = 1; i < MAX_PENDING_USERS; i++) {
            if (s_pending_users[i].timestamp < s_pending_users[oldest].timestamp) {
                oldest = i;
            }
        }
        strncpy(s_pending_users[oldest].open_id, open_id,
                sizeof(s_pending_users[oldest].open_id) - 1);
        s_pending_users[oldest].timestamp = (uint32_t)xTaskGetTickCount();
    }
    
    xSemaphoreGive(s_pending_mutex);
}

const char *feishu_get_latest_user(void)
{
    if (!s_pending_mutex || s_pending_count == 0) return NULL;
    
    xSemaphoreTake(s_pending_mutex, portMAX_DELAY);
    
    /* 返回最新的用户 */
    int latest = 0;
    for (int i = 1; i < s_pending_count; i++) {
        if (s_pending_users[i].timestamp > s_pending_users[latest].timestamp) {
            latest = i;
        }
    }
    
    static char result[64];
    strncpy(result, s_pending_users[latest].open_id, sizeof(result) - 1);
    xSemaphoreGive(s_pending_mutex);
    
    return result;
}

/* ============ 任务入口 ============ */

bool feishu_is_connected(void)
{
    return s_feishu_connected;
}

void feishu_bridge_task(void *pvParameters)
{
    ESP_LOGI(TAG, "飞书桥接任务启动");
    
    s_pending_mutex = xSemaphoreCreateMutex();
    
    /* 尝试飞书认证 */
    esp_err_t auth_err = feishu_get_tenant_token();
    if (auth_err == ESP_OK) {
        ESP_LOGI(TAG, "✓ 飞书认证成功，等待消息...");
    } else if (auth_err == ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "飞书凭证未配置，仅通过 MQTT/串口控制");
    } else {
        ESP_LOGW(TAG, "飞书认证失败，将在后台重试");
    }
    
    /* 启动 HTTP Server 接收 Webhook */
    start_http_server();
    
    /* 主循环: 处理飞书回复队列 + Token 续期 */
    feishu_msg_t out_msg;
    
    while (1) {
        /* 检查是否有需要回复的消息 */
        if (g_feishu_reply_queue) {
            if (xQueueReceive(g_feishu_reply_queue, &out_msg, 
                              pdMS_TO_TICKS(1000)) == pdTRUE) {
                /* 获取最近的飞书用户 */
                const char *open_id = feishu_get_latest_user();
                if (open_id && strlen(open_id) > 0) {
                    feishu_send_message(open_id, "open_id", out_msg.content);
                } else {
                    ESP_LOGW(TAG, "没有待回复的飞书用户");
                }
            }
        }
        
        /* 定期续期 Token (每小时检查一次) */
        static uint32_t last_token_check = 0;
        uint32_t now = (uint32_t)xTaskGetTickCount();
        if (now - last_token_check > pdMS_TO_TICKS(3600000)) {
            feishu_ensure_token();
            last_token_check = now;
        }
        
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
