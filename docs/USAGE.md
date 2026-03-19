# Open CLAW - 使用指南 v1.1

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
- 飞书配置（可选）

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

### 模型切换

```bash
# 切换到 DeepSeek (provider=1)
{"cmd":"model","provider":1}

# 切换到通义千问 (provider=2)
{"cmd":"model","provider":2}

# 切换到 Claude Opus (provider=3)
{"cmd":"model","provider":3}

# 切换到自定义 OpenAI 兼容 API
{"cmd":"model","provider":4,"endpoint":"https://your-api.com","model":"your-model-name"}

# 指定模型名称（使用预置供应商的非默认模型）
{"cmd":"model","provider":1,"model":"deepseek-coder"}
```

### API Key 管理

```bash
# 设置通用 API Key (OpenAI)
{"cmd":"setkey","key":"sk-xxx"}

# 设置 DeepSeek API Key
{"cmd":"setkey","key":"sk-xxx","provider":1}

# 设置通义千问 API Key
{"cmd":"setkey","key":"sk-xxx","provider":2}

# 设置 Claude API Key
{"cmd":"setkey","key":"sk-xxx","provider":3}

# 设置自定义 API Key
{"cmd":"setkey","key":"sk-xxx","provider":4}
```

### 飞书配置

```bash
# 配置飞书应用凭证
{"cmd":"feishu","app_id":"cli_xxxxx","app_secret":"xxxxxxxxxxxxx"}

# 配置后重启设备以生效
```

### 系统命令

```bash
# 查询设备状态（含模型和飞书状态）
{"cmd":"status"}
```

## 多模型支持

### 支持的供应商

| # | 供应商 | API 地址 | 默认模型 | API 格式 |
|---|--------|----------|----------|----------|
| 0 | OpenAI | api.openai.com | gpt-4o-mini | OpenAI |
| 1 | DeepSeek | api.deepseek.com | deepseek-chat | OpenAI |
| 2 | 通义千问 | dashscope.aliyuncs.com | qwen-plus | OpenAI |
| 3 | Claude | api.anthropic.com | claude-opus-4 | Anthropic |
| 4 | 自定义 | 用户指定 | 用户指定 | OpenAI |

### API 兼容性说明

- **OpenAI 兼容格式** (0, 1, 2, 4): 使用标准的 `/v1/chat/completions` 端点，`Authorization: Bearer` 认证
- **Anthropic 格式** (3): 使用 `/v1/messages` 端点，`x-api-key` header 认证，`anthropic-version: 2023-06-01`

## 飞书集成

### 创建飞书应用

1. 登录 [飞书开放平台](https://open.feishu.cn/)
2. 创建「企业自建应用」
3. 记录 `App ID` 和 `App Secret`
4. 添加「事件订阅」:
   - 事件类型: `im.message.receive_v1`（接收消息）
   - 请求地址: `http://<ESP32公网IP>/feishu/webhook`
5. 添加权限:
   - `im:message` — 获取与发送单聊、群组消息
   - `im:message:send_as_bot` — 以应用身份发送消息
6. 发布应用

### 内网穿透

ESP32 通常在内网，飞书需要公网访问 Webhook。可选方案：

**方案一：路由器端口转发**
```
公网 80 → ESP32_IP:80
```

**方案二：frp 内网穿透**
```bash
# frpc.ini
[feishu-webhook]
type = tcp
local_ip = 192.168.1.x  # ESP32 IP
local_port = 80
remote_port = 8080
```

**方案三：ngrok**
```bash
ngrok http 192.168.1.x:80
```

### 飞书控制示例

给 Bot 发送自然语言消息：

| 你说 | LLM 解析 | 执行 |
|------|----------|------|
| "开灯" | gpio_set(pin=2, level=1) | GPIO2 HIGH |
| "关灯" | gpio_set(pin=2, level=0) | GPIO2 LOW |
| "LED 闪3下" | gpio_blink(pin=2, times=3) | GPIO2 blink |
| "读温度" | get_sensor(temperature) | 传感器读取 |
| "调暗一点" | pwm_set(pin=2, duty=64) | PWM 输出 |

### Webhook 事件处理

ESP32 内置 HTTP Server 接收飞书回调：

- `GET /health` — 健康检查
- `POST /feishu/webhook` — 飞书事件回调
  - 自动处理 `url_verification`（飞书验证 URL）
  - 解析 `im.message.receive_v1` 事件
  - 文本消息 → LLM 队列 → 外设控制 → 飞书回复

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
idf.py monitor | grep "feishu-bridge"

# 查看内存使用
# 在串口中发送: {"cmd":"status"}

# 检查 WiFi 连接
# 日志中查找 "WiFi 连接成功"

# 检查飞书连接
# 日志中查找 "飞书认证成功"
```
