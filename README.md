# My-HA

个人 Home Assistant 生态仓库：ESPHome 设备配置、自定义组件与 HA 自动化蓝图。

## 目录结构

```
.
├── ESPHome/                # ESPHome 配置与自定义组件
│   ├── *.yaml              # 各设备顶层配置
│   ├── common/             # Tab5 HMI 共享配置（LVGL 页面 / 脚本 / 字体 / 图片 / 音效）
│   ├── components/         # 自定义 ESPHome 外部组件
│   ├── fonts/              # 中文字体文件
│   ├── grove_vision_ai/    # Grove Vision AI V2 组件
│   ├── reTerminal-E1001-conf/
│   └── reTerminal-E1002-conf/
└── Blueprints/             # Home Assistant 自动化蓝图（支持一键导入）
```

## ESPHome 设备

| 配置 | 设备 | 说明 |
| --- | --- | --- |
| `ESPHome/m5stack-tab5.yaml` | M5Stack Tab5 | HA 触屏中控（LVGL 界面 + Sendspin / Music Assistant 播放器 + 摄像头） |
| `ESPHome/tab5-display-test.yaml` | M5Stack Tab5 | 屏幕显示测试（st7121 驱动） |
| `ESPHome/m5stack_dial_media_controller_lvgl.yaml` | M5Stack Dial | 旋钮媒体控制器 |
| `ESPHome/respeaker-xvf3800.yaml` | ReSpeaker XVF3800 | 语音助手 |
| `ESPHome/reTerminal-E1001-conf/` | reTerminal E1001 | 墨水屏面板（日历 / 仪表盘图片 / 电池 / BLE 扫描） |
| `ESPHome/reTerminal-E1002-conf/` | reTerminal E1002 | 7.3" 六色墨水屏（时钟 / 温湿度 / 校园卡消费日报） |
| `ESPHome/grove_vision_ai_example.yaml` | Grove Vision AI V2 | 视觉检测示例 |
| `ESPHome/grove_vision_ai_video_stream_example.yaml` | Grove Vision AI V2 | 视频流示例 |
| `ESPHome/ble_debug_tool.yaml` | XIAO ESP32S3 | BLE 调试工具（Web 控制台） |
| `ESPHome/easytier.yaml` | ESP32-S3 | EasyTier 虚拟组网节点（经 EasyTier 隧道直连设备 API） |

### 自定义组件（`ESPHome/components/`）

| 组件 | 说明 |
| --- | --- |
| `st7121` | Tab5 显示驱动 |
| `st7123` | Tab5 触摸驱动 |
| `sendspin` | Sendspin 客户端（Music Assistant 播放器） |
| `m5_tab5_camera` | Tab5 摄像头 |
| `generic_image` | 图像渲染 |
| `lyrics_fetcher` | 歌词获取 |
| `rs485_bridge` | RS485 Web 透传桥 |
| `ble_debug` | BLE 调试 Web 控制台 |
| `pi4ioe5v6408` | PI4IOE5V6408 I2C IO 扩展 |
| `easytier` | EasyTier 虚拟组网（Mesh VPN 节点） |

## EasyTier 虚拟组网（`easytier` 组件）

把上游 [easytier-esp](https://github.com/myqfeng/easytier-esp)（EasyTier 协议的 ESP32 实现）封装为 ESPHome external component，核心源码已 vendor 到组件内（`etcore/`），编译不依赖外部 registry。

- **组网配置热更新**：网络名 / 密钥 / 入口节点 / 静态 IP 等上游 TOML 全量配置项，在设备默认 web 页下方的 EasyTier 面板配置即可，存 NVS，无需重新编译
- **HA 直连设备 API**：设备加入 EasyTier 虚拟网后，HA 可经隧道直接访问设备（API / web 页），无需端口暴露
- **状态与诊断实体**：状态 / 虚拟 IP / peer id / 直连数 / 丢包 / 延迟等 sensor，路由明细（主机名 / 虚拟 IP / 下一跳主机名）text sensor，重启组网 button
- **默认页内嵌面板**：通过 `web_server` 的 `js_include` 注入设备默认 web 页（实体区下方），含实时状态卡（路由明细表 + 生效配置）、配置表单、重启组网 / 恢复缺省、ping 诊断（ICMP 走虚拟网卡，验证数据面连通）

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
