/*
 * Open CLAW - LLM Client
 * 
 * 职责:
 * - 支持多模型供应商 (OpenAI/DeepSeek/Qwen/Claude/自定义)
 * - 构造 Chat Completion 请求 (OpenAI 兼容 或 Anthropic 格式)
 * - 解析 SSE 流式/非流式响应
 * - 提取 function_call 并转发到命令解析器
 * - 支持工具注册 (GPIO 控制作为工具)
 */

#ifndef LLM_CLIENT_H
#define LLM_CLIENT_H

#include "openclaw_types.h"

/**
 * @brief LLM Client 任务入口
 *        FreeRTOS 任务，从 g_llm_cmd_queue 接收命令
 */
void llm_client_task(void *pvParameters);

/**
 * @brief 发送聊天请求到 LLM API
 * 
 * @param user_msg 用户消息
 * @param system_prompt 系统提示
 * @param out_response 输出缓冲区
 * @param max_len 缓冲区大小
 * @return esp_err_t
 */
esp_err_t llm_chat(const char *user_msg, const char *system_prompt,
                   char *out_response, size_t max_len);

/**
 * @brief 注册可用工具 (Function Calling)
 */
esp_err_t llm_register_tools(const llm_tool_t *tools, int count);

/**
 * @brief 切换 LLM 供应商
 * 
 * @param provider 供应商枚举值
 * @return esp_err_t
 */
esp_err_t llm_set_provider(llm_provider_t provider);

/**
 * @brief 设置自定义 OpenAI 兼容 API
 * 
 * @param endpoint API 地址
 * @param model 模型名称 (NULL 则保留当前值)
 * @return esp_err_t
 */
esp_err_t llm_set_custom_endpoint(const char *endpoint, const char *model);

/**
 * @brief 获取当前供应商名称
 */
const char *llm_get_provider_name(void);

#endif /* LLM_CLIENT_H */
