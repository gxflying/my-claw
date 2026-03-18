# Open CLAW - 使用指南

## 硬件需求

- ESP32 开发板 (ESP32-DevKitC / NodeMCU-32S 等)
- LED（可选，板载 GPIO2 通常有 LED）
- 杜邦线若干
- USB 数据线

## 快速开始

### 1. 环境准备

```bash
# 安装 ESP-IDF (v5.x)
mkdir -p ~/esp
cd ~/esp
git clone --recursive https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32
. $HOME/esp/esp-idf/export.sh
```

### 2. 配置项目

```bash
cd openclaw-firmware
idf.py menuconfig
```

在 **Open CLAW Configuration** 中配置：
- WiFi SSID / Password
- LLM API Endpoint (默认 OpenAI)
- MQTT Broker URI

### 3. 设置 API Key

烧录后通过串口发送：

```json
{"cmd":"setkey","key":"sk-your-api-key-here"}
```

### 4. 编译 & 烧录

```bash
idf.py build flash monitor
```

## 串口命令参考

### LED 控制

```bash
# 开灯
{"cmd":"gpio","pin":2,"action":"on"}

# 关灯
{"cmd":"gpio","pin":2,"action":"off"}

# 闪烁3次
{"cmd":"blink","pin":2,"times":3}

# 闪烁5次，间隔200ms
{"cmd":"blink","pin":2,"times":5,"interval_ms":200}
```

### LLM 对话

```bash
# 普通对话
{"cmd":"chat","msg":"你好"}

# 让 AI 控制硬件（AI 会自动调用 GPIO 工具）
{"cmd":"chat","msg":"帮我把 LED 闪5下"}
{"cmd":"chat","msg":"现在几点了？温度多少？"}
{"cmd":"chat","msg":"把灯调暗一点"}
```

### 系统命令

```bash
# 查询设备状态
{"cmd":"status"}

# 设置 API Key
{"cmd":"setkey","key":"sk-xxx"}
```

## MQTT 命令

### 主题结构

| 主题 | 方向 | 说明 |
|------|------|------|
| `openclaw/{id}/cmd` | 下行 | GPIO 控制命令 |
| `openclaw/{id}/llm` | 下行 | LLM 对话请求 |
| `openclaw/{id}/status` | 上行 | 设备状态/LLM回复 |
| `openclaw/{id}/sensor` | 上行 | 传感器数据 |

### 发送 GPIO 命令

```bash
mosquitto_pub -t "openclaw/device01/cmd" \
  -m '{"type":"digital_write","pin":2,"value":1}'
```

### 发送 LLM 对话

```bash
mosquitto_pub -t "openclaw/device01/llm" \
  -m "帮我开灯"
```

### 监听状态

```bash
mosquitto_sub -t "openclaw/device01/#" -v
```

## Function Calling 工具

LLM 可自动调用以下工具：

| 工具名 | 功能 | 参数 |
|--------|------|------|
| `gpio_set` | 设置引脚电平 | pin, level(0/1) |
| `gpio_blink` | LED 闪烁 | pin, times, interval_ms |
| `gpio_read` | 读取引脚电平 | pin |
| `pwm_set` | PWM 输出 | pin, duty(0-255), freq_hz |
| `get_sensor` | 读取传感器 | sensor(temperature/humidity/...) |

## 添加自定义工具

在 `llm_client.c` 中添加新的工具定义：

```c
static const llm_tool_t my_tools[] = {
    {
        .name = "relay_control",
        .description = "控制继电器开关",
        .parameters_json = "{"
            "\"type\":\"object\","
            "\"properties\":{"
                "\"relay\":{\"type\":\"integer\",\"enum\":[1,2]},"
                "\"state\":{\"type\":\"string\",\"enum\":[\"on\",\"off\"]}"
            "}"
        "}"
    },
};
```

然后在 `llm_client_task` 启动时注册：

```c
llm_register_tools(my_tools, sizeof(my_tools) / sizeof(my_tools[0]));
```

## 扩展传感器

在 `sensor_task` 中添加传感器驱动：

```c
// DHT11 示例
#include "dht.h"

float temperature, humidity;
dht_read_float_data(DHT_TYPE_DHT11, GPIO_NUM_15, &humidity, &temperature);

sensor_data_t data = {
    .type = SENSOR_TYPE_TEMPERATURE,
    .value = temperature,
};
strncpy(data.unit, "°C", sizeof(data.unit) - 1);
xQueueSend(g_sensor_data_queue, &data, pdMS_TO_TICKS(100));
```

## 调试技巧

```bash
# 查看实时日志
idf.py monitor

# 只看特定模块
idf.py monitor | grep "llm-client"

# 查看内存使用
# 在串口中发送: {"cmd":"status"}

# 检查 WiFi 连接
# 日志中查找 "WiFi 连接成功"
```
