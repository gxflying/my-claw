/*
 * Open CLAW - Command Parser
 * 
 * 职责:
 * - 解析串口/队列输入的 JSON 命令
 * - 区分 GPIO 命令和 LLM 对话
 * - 转发到对应队列
 */

#ifndef CMD_PARSER_H
#define CMD_PARSER_H

#include "openclaw_types.h"

/**
 * @brief 命令解析任务
 *        监听串口输入，解析 JSON 命令
 */
void cmd_parser_task(void *pvParameters);

#endif /* CMD_PARSER_H */
