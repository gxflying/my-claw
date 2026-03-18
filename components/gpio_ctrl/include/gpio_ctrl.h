/*
 * Open CLAW - GPIO Controller
 * 
 * 职责:
 * - 数字 IO 控制 (读/写)
 * - PWM 输出 (LEDC)
 * - ADC 读取
 * - LED 闪烁
 * - 舵机控制
 */

#ifndef GPIO_CTRL_H
#define GPIO_CTRL_H

#include "openclaw_types.h"

/**
 * @brief 初始化 GPIO 控制模块
 *        配置默认引脚、LEDC 通道等
 */
void gpio_ctrl_init(void);

/**
 * @brief GPIO 控制任务
 *        从 g_gpio_cmd_queue 接收命令并执行
 */
void gpio_ctrl_task(void *pvParameters);

/**
 * @brief 传感器数据采集任务
 *        周期性读取传感器并发送到 g_sensor_data_queue
 */
void sensor_task(void *pvParameters);

#endif /* GPIO_CTRL_H */
