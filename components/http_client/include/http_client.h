/*
 * Open CLAW - HTTP Client Wrapper
 * 封装 ESP-IDF 的 esp_http_client，提供简单的 POST JSON 接口
 */

#ifndef HTTP_CLIENT_H
#define HTTP_CLIENT_H

#include "esp_err.h"

/**
 * @brief 发送 POST JSON 请求
 * 
 * @param url 目标 URL
 * @param bearer_token Bearer Token (API Key)，为 NULL 则不添加
 * @param json_body JSON 请求体
 * @param out_response 输出响应体 (需调用方 free)
 * @return esp_err_t
 */
esp_err_t http_post_json(const char *url, const char *bearer_token,
                         const char *json_body, char **out_response);

/**
 * @brief 发送 GET 请求
 */
esp_err_t http_get(const char *url, const char *bearer_token,
                   char **out_response);

#endif /* HTTP_CLIENT_H */
