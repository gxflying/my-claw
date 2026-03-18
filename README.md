#powered by mimo-CLAW
# Open CLAW Firmware

> 基于 ESP32 + FreeRTOS 的边缘 AI Agent —— 接入大模型，控制万物。

## 架构概览

```
┌─────────────────────────────────────────────────────┐
│                   Open CLAW Firmware                │
│                                                     │
│  ┌──────────┐  ┌──────────┐  ┌───────────────────┐ │
│  │ WiFi 管理 │  │ MQTT桥接 │  │  HTTP LLM Client │ │
│  │  (Task)   │  │  (Task)  │  │    (Task)        │ │
│  └────┬─────┘  └────┬─────┘  └────────┬──────────┘ │
│       │              │                 │            │
│  ┌────┴──────────────┴─────────────────┴──────────┐ │
│  │              消息总线 (Queue/Event Group)       │ │
│  └────┬──────────────┬─────────────────┬──────────┘ │
│       │              │                 │            │
│  ┌────┴─────┐  ┌─────┴──────┐  ┌──────┴─────────┐ │
│  │ GPIO 控制 │  │ 传感器采集  │  │  命令解析器    │ │
│  │  (Task)   │  │  (Task)    │  │   (Task)      │ │
│  └──────────┘  └────────────┘  └───────────────┘ │
└─────────────────────────────────────────────────────┘
         │                                   │
    ┌────┴────┐                        ┌─────┴─────┐
    │  ESP32  │                        │ LLM API   │
    │  GPIO   │                        │(OpenAI等) │
    │  外设   │                        │ MQTT Broker│
    └─────────┘                        └───────────┘
```

## FreeRTOS 任务划分

| 任务 | 优先级 | 核心 | 职责 |
|------|--------|------|------|
| `wifi_mgr_task` | 5 (高) | 0 | WiFi 连接管理、断线重连 |
| `llm_client_task` | 4 | 1 | HTTP 调用大模型 API、解析响应 |
| `mqtt_bridge_task` | 3 | 0 | MQTT 消息桥接（双向） |
| `gpio_ctrl_task` | 4 | 1 | GPIO 读写、PWM、中断处理 |
| `sensor_task` | 2 | 0 | 传感器数据采集与上报 |
| `cmd_parser_task` | 3 | 1 | 解析 LLM 指令 → GPIO 操作 |

## 功能特性

- **大模型接入**: 支持 OpenAI / 兼容 API (豆包、通义千问等)
- **工具调用**: LLM 返回 function_call → 自动映射到 GPIO 操作
- **MQTT 桥接**: 可与 OpenClaw 主端联动，远程下发指令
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

# 3. 编译 & 烧录
idf.py build flash monitor

# 4. 通过串口发送指令测试
# 发送: {"cmd":"led","pin":2,"action":"on"}
```

## 配置说明 (menuconfig)

在 `idf.py menuconfig` → **Open CLAW Configuration** 中：

- `LLM API Endpoint`: 大模型 API 地址 (默认: https://api.openai.com)
- `LLM API Key`: API 密钥 (存储在 NVS)
- `LLM Model`: 模型名称 (默认: gpt-4o-mini)
- `MQTT Broker URI`: MQTT 服务器地址
- `WiFi SSID / Password`: 网络配置
- `GPIO Pin Mapping`: 引脚映射表

## License

Apache-2.0
