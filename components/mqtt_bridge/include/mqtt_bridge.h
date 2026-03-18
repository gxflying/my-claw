/*
 * Open CLAW - MQTT Bridge
 * 
 * 职责:
 * - 连接 MQTT Broker
 * - 订阅命令主题，转发到 LLM/GPIO 队列
 * - 发布状态和 LLM 回复
 * - 与 OpenClaw 主端联动
 */

#ifndef MQTT_BRIDGE_H
#define MQTT_BRIDGE_H

#include "openclaw_types.h"

/**
 * @brief MQTT 桥接任务
 */
void mqtt_bridge_task(void *pvParameters);

#endif /* MQTT_BRIDGE_H */
