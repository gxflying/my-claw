/*
 * Open CLAW - HTTP Client Implementation
 */

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_tls.h"

#include "http_client.h"

static const char *TAG = "http-client";

/* HTTP 响应收集器 */
typedef struct {
    char *data;
    int len;
    int capacity;
} http_response_buf_t;

static esp_err_t http_event_handler(esp_http_client_event_t *evt)
{
    http_response_buf_t *buf = (http_response_buf_t *)evt->user_data;
    
    switch (evt->event_id) {
        case HTTP_EVENT_ON_DATA:
            if (evt->data_len > 0) {
                int new_len = buf->len + evt->data_len;
                if (new_len >= buf->capacity) {
                    buf->capacity = new_len + 4096;
                    buf->data = realloc(buf->data, buf->capacity);
                    if (!buf->data) return ESP_FAIL;
                }
                memcpy(buf->data + buf->len, evt->data, evt->data_len);
                buf->len = new_len;
                buf->data[buf->len] = '\0';
            }
            break;
        default:
            break;
    }
    return ESP_OK;
}

esp_err_t http_post_json(const char *url, const char *bearer_token,
                         const char *json_body, char **out_response)
{
    http_response_buf_t resp_buf = {
        .data = malloc(4096),
        .len = 0,
        .capacity = 4096
    };
    
    if (!resp_buf.data) return ESP_ERR_NO_MEM;
    resp_buf.data[0] = '\0';
    
    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .user_data = &resp_buf,
        .timeout_ms = 30000,
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,  /* TLS */
    };
    
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        free(resp_buf.data);
        return ESP_FAIL;
    }
    
    esp_http_client_set_method(client, HTTP_METHOD_POST);
    esp_http_client_set_header(client, "Content-Type", "application/json");
    
    if (bearer_token && strlen(bearer_token) > 0) {
        char auth_header[256];
        snprintf(auth_header, sizeof(auth_header), "Bearer %s", bearer_token);
        esp_http_client_set_header(client, "Authorization", auth_header);
    }
    
    esp_http_client_set_post_field(client, json_body, strlen(json_body));
    
    esp_err_t err = esp_http_client_perform(client);
    
    int status_code = 0;
    if (err == ESP_OK) {
        status_code = esp_http_client_get_status_code(client);
        ESP_LOGI(TAG, "HTTP %d: %s", status_code, url);
    } else {
        ESP_LOGE(TAG, "HTTP 请求失败: %s", esp_err_to_name(err));
    }
    
    esp_http_client_cleanup(client);
    
    if (err == ESP_OK && status_code >= 200 && status_code < 300) {
        *out_response = resp_buf.data;
        return ESP_OK;
    } else {
        free(resp_buf.data);
        *out_response = NULL;
        return (err != ESP_OK) ? err : ESP_FAIL;
    }
}

esp_err_t http_get(const char *url, const char *bearer_token,
                   char **out_response)
{
    http_response_buf_t resp_buf = {
        .data = malloc(4096),
        .len = 0,
        .capacity = 4096
    };
    
    if (!resp_buf.data) return ESP_ERR_NO_MEM;
    resp_buf.data[0] = '\0';
    
    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .user_data = &resp_buf,
        .timeout_ms = 15000,
        .buffer_size = 4096,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        free(resp_buf.data);
        return ESP_FAIL;
    }
    
    if (bearer_token && strlen(bearer_token) > 0) {
        char auth_header[256];
        snprintf(auth_header, sizeof(auth_header), "Bearer %s", bearer_token);
        esp_http_client_set_header(client, "Authorization", auth_header);
    }
    
    esp_err_t err = esp_http_client_perform(client);
    int status_code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    
    if (err == ESP_OK && status_code >= 200 && status_code < 300) {
        *out_response = resp_buf.data;
        return ESP_OK;
    } else {
        free(resp_buf.data);
        *out_response = NULL;
        return (err != ESP_OK) ? err : ESP_FAIL;
    }
}
