# My-HA

个人 Home Assistant 生态仓库：ESPHome 设备配置、自定义组件与 HA 自动化蓝图。

## 目录结构

```
.
├── ESPHome/                       # ESPHome 配置与自定义组件
│   ├── *.yaml                     # 各设备顶层配置
│   ├── common/                    # Tab5 HMI 共享配置
│   │   ├── lvgl-main.yaml         #   LVGL 根配置（页面注册）
│   │   ├── lvgl-shell.yaml        #   全局导航外壳（应用栏 / 底部栏 / 手势）
│   │   ├── pages/                 #   各功能页面（dashboard / light / climate / media / voice / settings …）
│   │   ├── scripts/               #   业务脚本（media / lyrics / climate / timer / voice / orientation …）
│   │   ├── navigation/            #   导航组件
│   │   ├── tab5-v2-fonts/-globals/-images.yaml
│   │   ├── partitions.csv         #   Tab5 自定义分区表（NVS 64KB / OTA 槽 0x7E0000）
│   │   └── images / sounds / styles
│   ├── components/                # 自定义 ESPHome 外部组件（详见下表）
│   ├── fonts/                     # 中文字体（NotoSansSC 子集等）
│   ├── grove_vision_ai/           # Grove Vision AI V2 组件（含视频流）
│   ├── reTerminal-E1001-conf/     # reTerminal E1001 墨水屏面板
│   └── reTerminal-E1002-conf/     # reTerminal E1002 墨水屏面板
└── Blueprints/                    # Home Assistant 自动化蓝图（支持一键导入）
```

## ESPHome 设备

| 配置 | 设备 | 说明 |
| --- | --- | --- |
| `ESPHome/m5stack-tab5.yaml` | M5Stack Tab5 | HA 触屏中控（ESP32-P4，1280×720）：LVGL 界面 + 内置 Sendspin / Music Assistant 播放器 + 摄像头 + 语音助手 + RS-485 控制台 |
| `ESPHome/tab5-display-test.yaml` | M5Stack Tab5 | 屏幕显示测试（st7121 驱动） |
| `ESPHome/m5stack_dial_media_controller_lvgl.yaml` | M5Stack Dial | 旋钮媒体控制器（LVGL） |
| `ESPHome/respeaker-xvf3800.yaml` | ReSpeaker XVF3800 | 语音助手 |
| `ESPHome/xiao_ir_mate_v12.yaml` | XIAO ESP32C3 + IR Mate | 大金空调红外遥控（AEHA 帧还原 / 强力·舒适·省电·摆风附加功能） |
| `ESPHome/reTerminal-E1001-conf/` | reTerminal E1001 | 7.5" 黑白墨水屏 800×480：时钟 / 天气+5日预报 / 日程 / Uptime Kuma 状态 / 电池（`preview_render.py` 可离线重渲预览） |
| `ESPHome/reTerminal-E1002-conf/` | reTerminal E1002 | 7.3" Spectra E6 六色墨水屏 800×480：时钟 / 温湿度 / 校园卡消费日报 |
| `ESPHome/grove_vision_ai_example.yaml` | Grove Vision AI V2 | 视觉检测示例 |
| `ESPHome/grove_vision_ai_video_stream_example.yaml` | Grove Vision AI V2 | 视频流示例（ESP32-S3 PSRAM） |
| `ESPHome/ble_debug_tool.yaml` | XIAO ESP32S3 | BLE 调试工具（Web 控制台） |
| `ESPHome/easytier.yaml` | ESP32-S3 | EasyTier 虚拟组网节点（经 EasyTier 隧道直连设备 API） |

### M5Stack Tab5 中控（`m5stack-tab5.yaml`）

- **LVGL HMI**：13 个功能页面（dashboard / light / climate / environment / clock / timer / voice / system / player / sendspin / settings / OTA / idle），统一导航外壳，页面与脚本按 `common/pages/`、`common/scripts/` 拆分。
- **媒体播放**：内置 `sendspin`（2026.11.0）作为 Music Assistant 播放器（6 位配对码、噪声加密），媒体页直连 Music Assistant —— **烧录即可用，零 HA 侧配置**：
  - MA 播放器实体自发现（`conversation.process` 枚举 + friendly_name slug 自匹配）
  - 队列（服务端分页）/ 媒体库浏览（下钻 + 上一级 + 本地分页）/ 音箱分组（join/unjoin）
  - 点击播放、进度 seek；全部响应由 HA 侧模板压成紧凑文本行，设备端零 JSON 解析
- **摄像头**：`m5_tab5_camera` 组件，SC202CS 1280×720，PPA 旋转+缩放，硬件 JPEG 编码，经 ESPHome API 流式推送到 HA。
- **歌词**：`lyrics_fetcher` 组件经 LRCLIB 拉取，独立 FreeRTOS 任务避免阻塞 LVGL / API。
- **分区表**：`common/partitions.csv`（NVS 448KB→64KB，OTA 槽 0x7C0000→0x7E0000，每槽 +128KB）。⚠️ 分区表变更后必须 **USB 整片刷写**，不能 OTA。
- **RS-485**：`rs485_bridge` 组件经 `web_server` 端点透传（`POST /rs485/tx` / `GET /rs485/rx`），硬件半双工（RTS 自动驱动 DE/RE）。

### 自定义组件（`ESPHome/components/`）

| 组件 | 说明 |
| --- | --- |
| `st7121` | Tab5 MIPI-DSI 显示驱动 |
| `st7123` | Tab5 触摸驱动 |
| `m5_tab5_camera` | Tab5 摄像头（ESP32-P4 PPA + 硬件 JPEG，API 视频流） |
| `lyrics_fetcher` | LRCLIB 歌词获取（独立 FreeRTOS 任务） |
| `rs485_bridge` | RS485 Web 透传桥（挂在 ESPHome web_server 端点下） |
| `ble_debug` | BLE 调试 Web 控制台（扫描 / 连接 / 服务发现 / 读写 / Notify） |
| `pi4ioe5v6408` | PI4IOE5V6408 I2C GPIO 扩展 |
| `easytier` | EasyTier 虚拟组网（Mesh VPN 节点） |

> 注：旧版 `sendspin` / `generic_image` 外部组件已移除 —— ESPHome 2026.11.0 内置的 `sendspin` 组件已覆盖其功能。

### 组件详解（`ESPHome/components/`）

#### `st7121` — Tab5 显示驱动

M5Stack Tab5（ESP32-P4）MIPI-DSI 面板驱动，封装 ST7121 控制器的初始化序列与时序参数，实现为 ESPHome `display` 平台（基于核心 `mipi` 组件），支持 16/24bit 像素模式、显示旋转与测试卡。仅 ESP32-P4 变体可用。

#### `st7123` — Tab5 触摸驱动

Tab5 触摸屏（ST7123 控制器）的 ESPHome `touchscreen` 平台实现，I2C 通信，把多点触控事件接入 LVGL。

#### `m5_tab5_camera` — Tab5 摄像头

ESP32-P4 摄像头组件（自动加载核心 `camera`）：

- SC202CS 传感器 1280×720（唯一 16:9 模式），PPA 完成旋转（跟随面板姿态，180°/翻转）+ 缩放（stream_size，如 960×540，缩 encoder 像素量提升帧率）
- 硬件 JPEG 编码，经 ESPHome API 流式推送到 HA（码率受 JPEG 质量与分辨率控制）
- 自带修正版 SC202CS IPA 调优文件 `sc202cs_default.json`：基于 esphome PR #16944 的实测色准修正（AWB 增益窗口、可用 CCM 矩阵、低亮度阈值、饱和度/gamma），保留官方空间/黑电平标定（LSC/BLC）
- 暴露帧数 / 失败数 / 请求方数统计（`stat_frames_` 等原子计数，可在 sensor lambda 中读取）

配置项：`resolution` / `jpeg_quality` / `framerate` / `stream_size`。

#### `lyrics_fetcher` — LRCLIB 歌词获取

独立 FreeRTOS 任务做 HTTPS GET 的歌词拉取组件。核心 `http_request` 在主事件循环阻塞读响应，一次 lrclib.net 查询会冻住 LVGL / API / 摄像头 / 音频数秒——本组件把阻塞 I/O 移到专用任务，响应读入 PSRAM，原地挑选最匹配的 `syncedLyrics` 条目，在主循环触发 `on_result`（读 `result_data()`/`result_size()`，全程仅一次 LRC 尺寸的堆拷贝）或 `on_error`（短消息）。Tab5 用它做当前曲目的滚动歌词。

#### `rs485_bridge` — RS485 Web 透传桥

Tab5 板载 SIT3088 收发器（半双工）的 Web 透传：ESP32-P4 UART 原生 RS485 模式，RTS 自动驱动 DE/RE，无需手动拉 DIR。挂在 ESPHome `web_server`（自动加载）同端口下，无额外 HTTP 服务实例：

- `POST /rs485/tx` —— 发送原始字节（body 即总线数据）
- `GET /rs485/rx` —— 读缓冲（`{n, hex}`，`?raw=1`、`?clear=0`）
- `GET /rs485/status` —— 配置 + 计数器（JSON）
- `POST /rs485/config` —— 运行时改 UART 参数（JSON）
- `GET /rs485/` —— 轮询式控制台页面

⚠️ ESPHome IDF web server 只有在请求带非 form 的 Content-Type 时才把原始 body 递给 handler，`/rs485/tx` 与 `/rs485/config` 必须带 `Content-Type: application/octet-stream`（控制台页面已处理）。

#### `ble_debug` — BLE 调试 Web 控制台

通过 ESPHome 原生 Web 界面做 BLE 调试，功能对标 https://ble.doiot.cn/ ：扫描（名称 / MAC / 信号强度 / 广播服务 UUID，按信号排序）、连接、服务发现、读 / 写 / Notify。基于 `esp32_ble_client` + `esp32_ble_tracker`，通过 text_sensor（状态 / 扫描结果 / 服务列表 / 终端）与 switch（Notify）接入自动化。配套 `ble_debug_tool.yaml` 使用。

#### `pi4ioe5v6408` — I2C GPIO 扩展

PI4IOE5V6408 I2C GPIO 扩展器的 ESPHome `gpio_expander` 平台实现，支持输入/输出模式、上/下拉、反相、中断引脚与复位引脚，用于 Tab5 的外设电源/使能脚扩展。

#### `easytier` — EasyTier 虚拟组网（Mesh VPN 节点）

把上游 [easytier-esp](https://github.com/myqfeng/easytier-esp)（EasyTier 协议的 ESP32 实现）封装为 ESPHome external component，核心源码已 vendor 到组件内（`etcore/`），编译不依赖外部 registry。

- **组网配置热更新**：网络名 / 密钥 / 入口节点 / 静态 IP 等上游 TOML 全量配置项，在设备默认 web 页下方的 EasyTier 面板配置即可，存 NVS，无需重新编译
- **HA 直连设备 API**：设备加入 EasyTier 虚拟网后，HA 可经隧道直接访问设备（API / web 页），无需端口暴露
- **状态与诊断实体**：状态 / 虚拟 IP / peer id / 直连数 / 丢包 / 延迟等 sensor，路由明细（主机名 / 虚拟 IP / 下一跳主机名）text sensor，重启组网 button
- **默认页内嵌面板**：通过 `web_server` 的 `js_include` 注入设备默认 web 页（实体区下方），含实时状态卡（路由明细表 + 生效配置）、配置表单、重启组网 / 恢复缺省、ping 诊断（ICMP 走虚拟网卡，验证数据面连通）

> 注：旧版 `sendspin` / `generic_image` 外部组件已移除 —— ESPHome 2026.11.0 内置的 `sendspin` 组件已覆盖其功能。

## 蓝图一键导入

点击下方按钮，在已登录的 Home Assistant 中即可直接打开"导入蓝图"页面（需 Home Assistant 2024.6+）。

### Shelly BLU Remote Control ZB — BTHome 四通道设备切换器

用 Shelly BLU 遥控器（BTHome 蓝牙）控制 4 个设备：左右键开关、滚轮按设备类型自动调节（灯亮度 / 窗帘开合 / 音量 / 温度）。

[![导入蓝图](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https://raw.githubusercontent.com/Desmond-Dong/My-HA/main/Blueprints/shelly_blu_remote_control_zb_bthome.yaml)

### ReCamera 检测 Webhook

接收 ReCamera 的检测结果，把原始 JSON 负载存入 `input_text` 实体。

[![导入蓝图](https://my.home-assistant.io/badges/blueprint_import.svg)](https://my.home-assistant.io/redirect/blueprint_import/?blueprint_url=https://raw.githubusercontent.com/Desmond-Dong/My-HA/main/Blueprints/reCamera.yaml)

## 相关链接

- [ESPHome 文档](https://esphome.io/)
- [Home Assistant 蓝图文档](https://www.home-assistant.io/docs/automation/using_blueprints/)
- [my.home-assistant.io 徽章说明](https://my.home-assistant.io/faq/)
