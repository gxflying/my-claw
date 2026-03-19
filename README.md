#powered by mimo-CLAW
# Open CLAW Firmware

> 基于 ESP32 + FreeRTOS 的边缘 AI Agent —— 接入大模型，控制万物。

## 架构概览

```
┌──────────────────────────────────────────────────────────────────┐
│                      Open CLAW Firmware v1.1                     │
│                                                                  │
│  ┌──────────┐  ┌──────────┐  ┌──────────┐  ┌─────────────────┐ │
│  │ WiFi 管理 │  │ MQTT桥接 │  │ 飞书桥接 │  │  Multi-LLM     │ │
│  │  (Task)   │  │  (Task)  │  │  (Task)  │  │  Client (Task) │ │
│  └────┬─────┘  └────┬─────┘  └────┬─────┘  └────────┬────────┘ │
│       │              │              │                 │          │
│  ┌────┴──────────────┴──────────────┴─────────────────┴────────┐ │
│  │              消息总线 (Queue/Event Group)                    │ │
│  └────┬──────────────┬──────────────┬─────────────────┬────────┘ │
│       │              │              │                 │          │
│  ┌────┴─────┐  ┌─────┴──────┐  ┌───┴──────┐  ┌──────┴────────┐ │
│  │ GPIO 控制 │  │ 传感器采集  │  │ 命令解析器│  │  HTTP Server  │ │
│  │  (Task)   │  │  (Task)    │  │  (Task)  │  │  (飞书 Webhook)│ │
│  └──────────┘  └────────────┘  └──────────┘  └───────────────┘ │
└──────────────────────────────────────────────────────────────────┘
         │                    │                       │
    ┌────┴────┐         ┌────┴─────┐            ┌────┴─────────┐
    │  ESP32  │         │ LLM APIs │            │  飞书 Bot    │
    │  GPIO   │         │(多供应商) │            │  开放平台    │
    │  外设   │         └──────────┘            └──────────────┘
    └─────────┘
```

## 消息流程

### 飞书远程控制流程
```
飞书用户 → 飞书服务器 → Webhook POST → ESP32 HTTP Server
  → feishu_bridge 解析消息
  → g_llm_cmd_queue (LLM 解析)
  → llm_client 调用大模型 API (OpenAI/DeepSeek/Qwen/Claude)
  → function_call → g_gpio_cmd_queue
  → GPIO 控制外设
  → feishu_send_message 回复用户
```

### MQTT/串口控制流程
```
MQTT/串口 → cmd_parser 解析 → g_llm_cmd_queue / g_gpio_cmd_queue
  → LLM 解析 或 直接 GPIO 控制
  → MQTT 上报结果
```

## FreeRTOS 任务划分

| 任务 | 优先级 | 核心 | 职责 |
|------|--------|------|------|
| `wifi_mgr_task` | 5 (高) | 0 | WiFi 连接管理、断线重连 |
| `llm_client_task` | 4 | 1 | 多模型 API 调用、解析响应 |
| `mqtt_bridge_task` | 3 | 0 | MQTT 消息桥接（双向） |
| `feishu_bridge_task` | 2 | 0 | 飞书 Webhook 接收、消息路由 |
| `gpio_ctrl_task` | 4 | 1 | GPIO 读写、PWM、中断处理 |
| `sensor_task` | 2 | 0 | 传感器数据采集与上报 |
| `cmd_parser_task` | 3 | 1 | 串口 JSON 命令解析 |

## 支持的大模型

| 供应商 | 模型 | API 格式 | 默认模型 |
|--------|------|----------|----------|
| OpenAI | GPT-4o, GPT-4, o1 | OpenAI | gpt-4o-mini |
| DeepSeek | deepseek-chat, deepseek-coder | OpenAI | deepseek-chat |
| 通义千问 | qwen-plus, qwen-max | OpenAI | qwen-plus |
| Claude | Opus, Sonnet | Anthropic | claude-opus-4 |
| 自定义 | 任意兼容 API | OpenAI | - |

### 切换模型（串口命令）

```bash
# 切换到 DeepSeek
{"cmd":"model","provider":1}

# 切换到通义千问
{"cmd":"model","provider":2}

# 切换到 Claude Opus
{"cmd":"model","provider":3}

# 切换到自定义 API
{"cmd":"model","provider":4,"endpoint":"https://your-api.com","model":"your-model"}

# 设置对应 API Key
{"cmd":"setkey","key":"sk-xxx","provider":1}
```

**Provider 编号**: 0=OpenAI, 1=DeepSeek, 2=Qwen, 3=Claude, 4=Custom

## 飞书集成配置

### 1. 创建飞书应用

1. 登录 [飞书开放平台](https://open.feishu.cn)
2. 创建企业自建应用
3. 获取 `App ID` 和 `App Secret`
4. 在「事件订阅」中添加事件: `im.message.receive_v1`
5. 设置请求地址: `http://<ESP32公网IP>/feishu/webhook`
6. 在「权限管理」中开启: `im:message`, `im:message:send_as_bot`

### 2. 配置 ESP32

通过串口发送:
```bash
{"cmd":"feishu","app_id":"cli_xxxxx","app_secret":"xxxxxxxxx"}
```

重启设备后自动认证并启动 Webhook Server。

### 3. 内网穿透（如需公网访问）

如果 ESP32 在内网，需要配置端口转发或使用内网穿透工具:
- 路由器端口转发: 将公网 80 端口转发到 ESP32 的 80 端口
- frp / ngrok 等内网穿透工具
- 飞书 Webhook URL 设置为穿透后的公网地址

### 4. 使用飞书控制

在飞书中给 Bot 发消息:
- "帮我开灯" → LLM 解析 → GPIO SET pin=2 level=1
- "读取温度传感器" → LLM 解析 → GET_SENSOR
- "LED 闪 3 下" → LLM 解析 → GPIO_BLINK pin=2 times=3
- "切换到 DeepSeek" → 模型切换

## 功能特性

- **多模型接入**: OpenAI / DeepSeek / 通义千问 / Claude Opus / 自定义 API
- **飞书 Bot 集成**: 远程飞书消息控制外设，LLM 解析自然语言
- **工具调用**: LLM 返回 function_call → 自动映射到 GPIO 操作
- **MQTT 桥接**: 可与 OpenClaw 主端联动，远程下发指令
- **串口控制**: JSON 命令行控制所有功能
- **GPIO 控制**: 数字 IO、PWM、ADC、中断
- **传感器支持**: DHT11/22、BMP280、超声波等
- **OTA 更新**: 支持空中升级固件
- **安全**: TLS 加密、API Key 存储在 NVS

## 快速开始

```bash
# 1. 安装 ESP-IDF (v5.x)
# https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/

# 2. 配置项目
idf.py menuconfig
# → Open CLAW Configuration → 配置 WiFi、LLM、MQTT、飞书

# 3. 编译 & 烧录
idf.py build flash monitor

# 4. 通过串口发送指令测试
# 直接控制: {"cmd":"gpio","pin":2,"action":"on"}
# LLM 对话: {"cmd":"chat","msg":"帮我开灯"}
# 切换模型: {"cmd":"model","provider":1}
# 配置飞书: {"cmd":"feishu","app_id":"xxx","app_secret":"xxx"}
```

## 配置说明 (menuconfig)

在 `idf.py menuconfig` → **Open CLAW Configuration** 中：

### WiFi
- `WiFi SSID` / `WiFi Password`: 网络配置

### LLM
- `Default LLM API Endpoint`: 默认 API 地址
- `Default LLM Model`: 默认模型名称
- `LLM Max Response Tokens`: 最大响应 token 数
- `LLM Temperature`: 模型温度参数

### MQTT
- `MQTT Broker URI`: MQTT 服务器地址

### 飞书
- `Enable Feishu Integration`: 启用飞书集成 (默认开启)
- `Feishu Webhook HTTP Port`: Webhook 端口 (默认 80)

### GPIO
- `Status LED GPIO Pin`: 板载 LED 引脚

## License

Apache-2.0
