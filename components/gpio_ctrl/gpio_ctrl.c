/*
 * Open CLAW - GPIO Controller Implementation
 */

#include <string.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/adc.h"
#include "esp_adc_cal.h"
#include "esp_log.h"

#include "gpio_ctrl.h"
#include "openclaw_types.h"

static const char *TAG = "gpio-ctrl";

/* ============ 引脚配置 ============ */

/* 默认引脚映射 (可通过 menuconfig 或 MQTT 调整) */
#define PIN_LED_STATUS    CONFIG_OPENCLAW_GPIO_LED_PIN
#define PIN_LED_RED       4
#define PIN_LED_GREEN     5
#define PIN_LED_BLUE      18
#define PIN_RELAY_1       19
#define PIN_RELAY_2       21
#define PIN_BUTTON        0
#define PIN_ADC_LIGHT     34  /* ADC1_CH6 */
#define PIN_SERVO_1       25

/* LEDC PWM 通道 */
#define LEDC_CHANNEL_LED    LEDC_CHANNEL_0
#define LEDC_CHANNEL_SERVO  LEDC_CHANNEL_1
#define LEDC_TIMER          LEDC_TIMER_0
#define LEDC_MODE           LEDC_LOW_SPEED_MODE

/* ============ 初始化 ============ */

void gpio_ctrl_init(void)
{
    /* 数字输出引脚 */
    gpio_config_t output_conf = {
        .pin_bit_mask = (1ULL << PIN_LED_STATUS) | 
                        (1ULL << PIN_LED_RED) | 
                        (1ULL << PIN_LED_GREEN) | 
                        (1ULL << PIN_LED_BLUE) |
                        (1ULL << PIN_RELAY_1) | 
                        (1ULL << PIN_RELAY_2),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&output_conf);
    
    /* 按钮输入 */
    gpio_config_t input_conf = {
        .pin_bit_mask = (1ULL << PIN_BUTTON),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_NEGEDGE,
    };
    gpio_config(&input_conf);
    
    /* LEDC PWM 初始化 */
    ledc_timer_config_t ledc_timer = {
        .speed_mode = LEDC_MODE,
        .timer_num = LEDC_TIMER,
        .duty_resolution = LEDC_TIMER_8_BIT,  /* 0-255 */
        .freq_hz = 1000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&ledc_timer);
    
    ledc_channel_config_t ledc_channel = {
        .speed_mode = LEDC_MODE,
        .channel = LEDC_CHANNEL_LED,
        .timer_sel = LEDC_TIMER,
        .gpio_num = PIN_LED_STATUS,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&ledc_channel);
    
    /* 舵机 PWM 通道 */
    ledc_channel.channel = LEDC_CHANNEL_SERVO;
    ledc_channel.gpio_num = PIN_SERVO_1;
    ledc_timer.freq_hz = 50;  /* 舵机 50Hz */
    ledc_timer_config(&ledc_timer);
    ledc_channel_config(&ledc_channel);
    
    /* ADC 初始化 */
    adc1_config_width(ADC_WIDTH_BIT_12);
    adc1_config_channel_atten(ADC1_CHANNEL_6, ADC_ATTEN_DB_11);
    
    ESP_LOGI(TAG, "GPIO 初始化完成: LED=%d, Relay1=%d, Relay2=%d, Button=%d",
             PIN_LED_STATUS, PIN_RELAY_1, PIN_RELAY_2, PIN_BUTTON);
}

/* ============ 命令处理 ============ */

static void handle_digital_write(const gpio_command_t *cmd)
{
    gpio_set_level((gpio_num_t)cmd->pin, cmd->value);
    ESP_LOGI(TAG, "📤 GPIO %d → %s", cmd->pin, cmd->value ? "HIGH" : "LOW");
}

static void handle_digital_read(gpio_command_t *cmd)
{
    int level = gpio_get_level((gpio_num_t)cmd->pin);
    snprintf(cmd->response, sizeof(cmd->response), "GPIO %d = %d", cmd->pin, level);
    ESP_LOGI(TAG, "📥 %s", cmd->response);
}

static void handle_pwm_set(const gpio_command_t *cmd)
{
    ledc_set_freq(LEDC_MODE, LEDC_TIMER, cmd->duration_ms > 0 ? cmd->duration_ms : 1000);
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_LED, cmd->value);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_LED);
    ESP_LOGI(TAG, "🔆 PWM pin=%d duty=%d freq=%dHz",
             cmd->pin, cmd->value, cmd->duration_ms);
}

static void handle_blink(const gpio_command_t *cmd)
{
    int interval = cmd->duration_ms > 0 ? cmd->duration_ms : 500;
    ESP_LOGI(TAG, "💡 LED 闪烁: pin=%d, %d 次, 间隔 %dms",
             cmd->pin, cmd->value, interval);
    
    for (int i = 0; i < cmd->value; i++) {
        gpio_set_level((gpio_num_t)cmd->pin, 1);
        vTaskDelay(pdMS_TO_TICKS(interval));
        gpio_set_level((gpio_num_t)cmd->pin, 0);
        vTaskDelay(pdMS_TO_TICKS(interval));
    }
}

static void handle_adc_read(gpio_command_t *cmd)
{
    int raw = adc1_get_raw(ADC1_CHANNEL_6);
    float voltage = raw * 3.3f / 4095.0f;
    snprintf(cmd->response, sizeof(cmd->response), 
             "ADC: raw=%d, %.2fV", raw, voltage);
    ESP_LOGI(TAG, "📊 %s", cmd->response);
}

static void handle_servo_set(const gpio_command_t *cmd)
{
    /* 舵机: 0.5ms-2.5ms 对应 0°-180° */
    /* 在 8-bit 50Hz 下: duty = angle/180 * (255*2.5/20 - 255*0.5/20) + 255*0.5/20 */
    float duty = (cmd->value / 180.0f) * (31.875f - 6.375f) + 6.375f;
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL_SERVO, (uint32_t)duty);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL_SERVO);
    ESP_LOGI(TAG, "🔄 舵机: pin=%d, angle=%d°, duty=%d",
             cmd->pin, cmd->value, (uint32_t)duty);
}

/* ============ 任务入口 ============ */

void gpio_ctrl_task(void *pvParameters)
{
    ESP_LOGI(TAG, "GPIO 控制任务启动");
    
    gpio_command_t cmd;
    
    while (1) {
        if (xQueueReceive(g_gpio_cmd_queue, &cmd, portMAX_DELAY) == pdTRUE) {
            switch (cmd.type) {
                case GPIO_CMD_DIGITAL_WRITE:
                    handle_digital_write(&cmd);
                    break;
                case GPIO_CMD_DIGITAL_READ:
                    handle_digital_read(&cmd);
                    break;
                case GPIO_CMD_PWM_SET:
                    handle_pwm_set(&cmd);
                    break;
                case GPIO_CMD_BLINK:
                    handle_blink(&cmd);
                    break;
                case GPIO_CMD_ADC_READ:
                    handle_adc_read(&cmd);
                    break;
                case GPIO_CMD_SERVO_SET:
                    handle_servo_set(&cmd);
                    break;
                default:
                    ESP_LOGW(TAG, "未知命令类型: %d", cmd.type);
                    break;
            }
        }
    }
}

/* ============ 传感器任务 ============ */

void sensor_task(void *pvParameters)
{
    ESP_LOGI(TAG, "传感器采集任务启动");
    
    /* 模拟传感器数据 (实际项目替换为真实驱动) */
    while (1) {
        /* ADC 光照传感器 */
        int raw = adc1_get_raw(ADC1_CHANNEL_6);
        float voltage = raw * 3.3f / 4095.0f;
        
        sensor_data_t data = {
            .type = SENSOR_TYPE_LIGHT,
            .value = voltage,
            .timestamp = (uint32_t)(esp_timer_get_time() / 1000),
        };
        strncpy(data.unit, "V", sizeof(data.unit) - 1);
        
        xQueueSend(g_sensor_data_queue, &data, pdMS_TO_TICKS(100));
        
        /* 每 5 秒采集一次 */
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
