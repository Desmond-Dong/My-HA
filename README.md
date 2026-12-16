# My-HA

个人 Home Assistant 生态仓库：ESPHome 设备配置、自定义组件与 HA 自动化蓝图。

## 目录结构

```
.
├── ESPHome/                       # ESPHome 配置
│   ├── *.yaml                     # 设备顶层配置（见下方设备一览）
│   ├── common/                    # Tab5 HMI 共享配置
│   │   ├── lvgl-main.yaml         # LVGL 根配置（页面注册）
│   │   ├── lvgl-shell.yaml        # 全局导航外壳（应用栏 / 底部栏 / 手势）
│   │   ├── pages/                 # 功能页面
│   │   ├── scripts/               # 业务脚本
│   │   ├── tab5-v2-fonts/-globals/-images.yaml
│   │   ├── partitions.csv         # Tab5 自定义分区表
│   │   └── images / sounds / styles
│   ├── components/                # 自定义外部组件（见下方组件一览）
│   ├── fonts/                     # 中文字体
│   ├── grove_vision_ai/           # Grove Vision AI V2 组件
│   ├── reTerminal-E1001-conf/     # reTerminal E1001 墨水屏面板
│   └── reTerminal-E1002-conf/     # reTerminal E1002 墨水屏面板
└── Blueprints/                    # HA 自动化蓝图（一键导入）
```

## 设备一览

| 配置 | 设备 | 说明 |
| --- | --- | --- |
| [`m5stack-tab5.yaml`](#m5stack-tab5-中控) | M5Stack Tab5 | HA 触屏中控（详见下节） |
| `tab5-display-test.yaml` | M5Stack Tab5 | 屏幕显示测试 |
| `m5stack_dial_media_controller_lvgl.yaml` | M5Stack Dial | 旋钮媒体控制器 |
| `respeaker-xvf3800.yaml` | ReSpeaker XVF3800 | 语音助手 |
| `xiao_ir_mate_v12.yaml` | XIAO ESP32C3 + IR Mate | 大金空调红外遥控（AEHA 帧还原 + 附加功能） |
| `reTerminal-E1001-conf/` | reTerminal E1001 | 7.5" 黑白墨水屏：时钟 / 天气 / 日程 / 服务状态 |
| `reTerminal-E1002-conf/` | reTerminal E1002 | 7.3" 六色墨水屏：时钟 / 温湿度 / 校园卡消费日报 |
| `grove_vision_ai_example.yaml` | Grove Vision AI V2 | 视觉检测示例 |
| `grove_vision_ai_video_stream_example.yaml` | Grove Vision AI V2 | 视频流示例 |
| `ble_debug_tool.yaml` | XIAO ESP32S3 | BLE 调试工具（配套 `ble_debug` 组件） |
| `easytier.yaml` | ESP32-S3 | EasyTier 组网节点（配套 `easytier` 组件） |

## M5Stack Tab5 中控

ESP32-P4 / 1280×720 触屏，仓库主力设备。

- **UI**：LVGL，13 个功能页面（`common/pages/`），统一导航外壳与手势（`common/lvgl-shell.yaml`）
- **媒体**：内置 `sendspin`（2026.11.0）作为 Music Assistant 播放器；媒体页**直连 MA，烧录即可用，零 HA 侧配置** —— 实体自发现、队列分页、媒体库浏览、音箱分组、点击播放、seek
- **摄像头**：`m5_tab5_camera` 组件，SC202CS 1280×720，PPA 旋转+缩放，硬件 JPEG，经 API 推流到 HA
- **歌词**：`lyrics_fetcher` 组件经 LRCLIB 拉取，独立任务不阻塞 UI
- **RS-485**：`rs485_bridge` 组件，Web 控制台透传
- **分区表**：自定义 `common/partitions.csv`（NVS 448KB→64KB，OTA 槽各 +128KB）
  ⚠️ 分区表变更后必须 **USB 整片刷写**，不能 OTA

## 自定义组件（`ESPHome/components/`）

> 旧版 `sendspin` / `generic_image` 组件已移除：ESPHome 2026.11.0 内置的 `sendspin` 已覆盖其功能。

### st7121 / st7123 — Tab5 屏幕与触摸驱动

| | |
| --- | --- |
| 平台 | `display`（MIPI-DSI，基于核心 `mipi`）/ `touchscreen`（I2C） |
| 功能 | ST7121 面板初始化与时序；ST7123 多点触控接入 LVGL |
| 限制 | 仅 ESP32-P4 变体 |

### m5_tab5_camera — Tab5 摄像头

| | |
| --- | --- |
| 平台 | 自动加载核心 `camera`（仅 ESP32-P4） |
| 功能 | SC202CS 1280×720 → PPA 旋转+缩放 → 硬件 JPEG → ESPHome API 推流 |
| 配置项 | `resolution` / `jpeg_quality` / `framerate` / `stream_size` |
| 附加 | 修正版 IPA 调优文件（基于 esphome PR #16944 色准修正，保留官方 LSC/BLC）；帧数/失败数/请求方数统计 |

### lyrics_fetcher — LRCLIB 歌词获取

| | |
| --- | --- |
| 功能 | HTTPS GET 拉取歌词，任务内解析 `syncedLyrics` |
| 配置项 | `url` / `on_result` / `on_error` |
| 为什么 | 核心 `http_request` 在主循环阻塞读响应，查询一次冻住 LVGL/API/音频数秒；本组件移到独立 FreeRTOS 任务 + PSRAM 缓冲 |

### rs485_bridge — RS485 Web 透传桥

| | |
| --- | --- |
| 硬件 | Tab5 板载 SIT3088，UART 原生半双工（RTS 自动驱动 DE/RE） |
| 依赖 | 自动加载 `web_server`，同端口挂载，无额外 HTTP 实例 |
| 端点 | `POST /rs485/tx` 发送 · `GET /rs485/rx` 接收 · `GET /rs485/status` 状态 · `POST /rs485/config` 运行时改参 · `GET /rs485/` 控制台页 |
| 注意 | `/rs485/tx` 与 `/rs485/config` 必须带 `Content-Type: application/octet-stream`，否则 body 不会被投递 |

### ble_debug — BLE 调试 Web 控制台

| | |
| --- | --- |
| 功能 | 扫描 / 连接 / 服务发现 / 读 / 写 / Notify，功能对标 ble.doiot.cn |
| 依赖 | `esp32_ble_tracker` + `esp32_ble_client` |
| 实体 | text_sensor：状态 / 扫描结果 / 服务列表 / 终端；switch：Notify |
| 配套 | `ble_debug_tool.yaml` |

### pi4ioe5v6408 — I2C GPIO 扩展

| | |
| --- | --- |
| 平台 | `gpio_expander`（I2C） |
| 功能 | PI4IOE5V6408 8 路 IO：输入/输出、上/下拉、反相、中断、复位引脚 |

### easytier — EasyTier 虚拟组网

| | |
| --- | --- |
| 来源 | 封装上游 [easytier-esp](https://github.com/myqfeng/easytier-esp)，核心源码 vendor 在 `etcore/`，编译不依赖外部 registry |
| 配置热更新 | 网络名/密钥/入口节点/静态 IP 等 TOML 全量配置项，设备 web 页面板配置即存 NVS，无需重编译 |
| 用途 | HA 经 EasyTier 隧道直连设备 API / web 页，无需端口暴露 |
| 实体 | sensor：状态/虚拟 IP/peer id/直连数/丢包/延迟；text_sensor：路由明细；button：重启组网 |
| Web 面板 | `web_server` js_include 注入默认页：状态卡、配置表单、重启/恢复缺省、ping 诊断 |
| 配套 | `easytier.yaml` |

## 蓝图一键导入

点击徽章，在已登录的 Home Assistant 中打开"导入蓝图"页面（需 HA 2024.6+）。

### Shelly BLU Remote Control ZB — BTHome 四通道设备切换器

Shelly BLU 遥控器控制 4 个设备：左右键开关，滚轮按设备类型自动调节（灯亮度 / 窗帘 / 音量 / 温度）。

[![导入蓝图](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https://raw.githubusercontent.com/Desmond-Dong/My-HA/main/Blueprints/shelly_blu_remote_control_zb_bthome.yaml)

### ReCamera 检测 Webhook

接收 ReCamera 检测结果，原始 JSON 存入 `input_text` 实体。

[![导入蓝图](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https://raw.githubusercontent.com/Desmond-Dong/My-HA/main/Blueprints/reCamera.yaml)

## 相关链接

- [ESPHome 文档](https://esphome.io/)
- [Home Assistant 蓝图文档](https://www.home-assistant.io/docs/automation/using_blueprints/)
- [my.home-assistant.io 徽章说明](https://my.home-assistant.io/faq/)
