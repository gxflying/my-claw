/*
 * Open CLAW - 公共头文件
 * 定义所有任务间通信的数据结构
 */

#ifndef OPENCLAW_TYPES_H
#define OPENCLAW_TYPES_H

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

/* ============ 全局队列句柄 (在 main.c 中定义) ============ */

extern QueueHandle_t g_llm_cmd_queue;
extern QueueHandle_t g_gpio_cmd_queue;
extern QueueHandle_t g_mqtt_cmd_queue;
extern QueueHandle_t g_sensor_data_queue;
extern SemaphoreHandle_t g_nvs_mutex;

/* ============ GPIO 命令 ============ */

typedef enum {
    GPIO_CMD_DIGITAL_WRITE,   /* 设置数字输出 */
    GPIO_CMD_DIGITAL_READ,    /* 读取数字输入 */
    GPIO_CMD_PWM_SET,         /* 设置 PWM */
    GPIO_CMD_ADC_READ,        /* 读取 ADC */
    GPIO_CMD_BLINK,           /* 闪烁 LED */
    GPIO_CMD_SERVO_SET,       /* 舵机角度 */
} gpio_cmd_type_t;

typedef struct {
    gpio_cmd_type_t type;
    int pin;
    int value;        /* 高低电平 / PWM占空比 / 闪烁次数 */
    int duration_ms;  /* 闪烁间隔 / 持续时间 */
    char response[64]; /* 返回结果 */
} gpio_command_t;

/* ============ LLM 命令 ============ */

typedef enum {
    LLM_CMD_CHAT,         /* 普通对话 */
    LLM_CMD_FUNCTION,     /* 函数调用 */
    LLM_CMD_STATUS,       /* 查询状态 */
} llm_cmd_type_t;

typedef struct {
    llm_cmd_type_t type;
    char user_message[512];   /* 用户输入 */
    char system_prompt[256];  /* 系统提示 */
} llm_command_t;

/* ============ MQTT 消息 ============ */

typedef struct {
    char topic[128];
    char payload[512];
    int qos;
} mqtt_message_t;

/* ============ 传感器数据 ============ */

typedef enum {
    SENSOR_TYPE_TEMPERATURE,
    SENSOR_TYPE_HUMIDITY,
    SENSOR_TYPE_PRESSURE,
    SENSOR_TYPE_DISTANCE,
    SENSOR_TYPE_LIGHT,
} sensor_type_t;

typedef struct {
    sensor_type_t type;
    float value;
    uint32_t timestamp;  /* esp_timer_get_time() / 1000 */
    char unit[8];        /* "°C", "%", "hPa", "cm", "lux" */
} sensor_data_t;

/* ============ 工具定义 (Function Calling) ============ */

/* LLM 可调用的工具描述 */
typedef struct {
    const char *name;
    const char *description;
    const char *parameters_json;  /* JSON Schema */
} llm_tool_t;

#endif /* OPENCLAW_TYPES_H */
