/*
 * Open CLAW - Feishu Bridge
 * 
 * 职责:
 * - 获取 tenant_access_token (飞书应用身份)
 * - 轮询获取用户消息
 * - 发送回复消息
 * - 将消息转发到 LLM 队列，实现远程控制
 */

#ifndef FEISHU_BRIDGE_H
#define FEISHU_BRIDGE_H

#include "openclaw_types.h"

/**
 * @brief 飞书桥接任务
 *        轮询飞书消息 → LLM 解析 → GPIO 控制 → 飞书回复
 */
void feishu_bridge_task(void *pvParameters);

/**
 * @brief 向飞书发送回复消息
 * 
 * @param receive_id 接收者 ID (open_id / user_id / chat_id)
 * @param receive_id_type 接收者类型 ("open_id", "user_id", "chat_id", "union_id")
 * @param message_text 回复文本
 * @return esp_err_t
 */
esp_err_t feishu_send_message(const char *receive_id,
                               const char *receive_id_type,
                               const char *message_text);

/**
 * @brief 获取当前飞书连接状态
 */
bool feishu_is_connected(void);

#endif /* FEISHU_BRIDGE_H */
