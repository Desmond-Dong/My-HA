"""EasyTier 虚拟组网客户端 —— 封装 ESP-IDF 组件 myqfeng/easytier-esp。

把 ESP32 接入既有 EasyTier 虚拟网络并拿到虚拟 IP。ESPHome 的 api /
web_server 均监听 INADDR_ANY，因此 HA 可经 EasyTier 隧道跨站点直连本设备。

配置来源：设备默认 web 页的 EasyTier 面板（web_server js_include 注入，NVS 持久化）优先；
本组件 YAML 里的参数仅作为首次启动的缺省值。烧录后无需重新编译即可改网。

上游组件（ESP Component Registry）:
  https://components.espressif.com/components/myqfeng/easytier-esp

要求:
  - ESP-IDF >= 6.1（ESPHome 2026.12.0 起为默认框架）
  - 建议 ESP32-S3 + PSRAM（组件 Context 约 92 KiB，三个任务）
  - web_server（配置页挂在它上面，自动加载）
"""

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID
from esphome.core import CORE
from esphome.components.esp32 import (
    add_idf_sdkconfig_option,
    add_src_cmake,
    idf_version,
)

DEPENDENCIES = ["web_server_base"]
AUTO_LOAD = ["web_server", "sensor", "text_sensor", "switch", "button", "binary_sensor"]

DOMAIN = "easytier"

CONF_NETWORK_NAME = "network_name"
CONF_NETWORK_SECRET = "network_secret"
CONF_PEER = "peer"
CONF_HOSTNAME = "hostname"
CONF_INSTANCE_NAME = "instance_name"
CONF_INSTANCE_ID = "instance_id"
CONF_IPV4 = "ipv4"
CONF_DHCP = "dhcp"
CONF_ENABLE_ENCRYPTION = "enable_encryption"
CONF_MTU = "mtu"
CONF_MAX_CONNECTED_PEERS = "max_connected_peers"
CONF_EASYTIER_ID = "easytier_id"

# ---- 上游 Kconfig 调优项（全部可选；不填 = 沿用上游默认值） ----
CONF_LOG_LEVEL = "log_level"
CONF_RPC_MAX_TRANSACTIONS = "rpc_max_transactions"
CONF_RPC_REASSEMBLY_SLOTS = "rpc_reassembly_slots"
CONF_IO_TASK_STACK = "io_task_stack"
CONF_PROTO_TASK_STACK = "proto_task_stack"
CONF_DATA_TASK_STACK = "data_task_stack"
CONF_IO_TASK_PRIORITY = "io_task_priority"
CONF_PROTO_TASK_PRIORITY = "proto_task_priority"
CONF_DATA_TASK_PRIORITY = "data_task_priority"
CONF_QUEUE_RX_CTRL_DEPTH = "queue_rx_ctrl_depth"
CONF_QUEUE_TX_DEPTH = "queue_tx_depth"
CONF_QUEUE_RX_DATA_DEPTH = "queue_rx_data_depth"
CONF_QUEUE_SMALL_DEPTH = "queue_small_depth"
CONF_QUEUE_NETIF_DEPTH = "queue_netif_depth"

easytier_ns = cg.esphome_ns.namespace("easytier")
EasyTierComponent = easytier_ns.class_("EasyTierComponent", cg.Component)


def _validate_ipv4_cidr(value):
    """校验静态虚拟地址，如 10.144.144.66/24（前缀可省，默认 24）。"""
    import re

    s = cv.string_strict(value)
    m = re.fullmatch(r"(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})(?:/(\d{1,2}))?", s)
    if not m:
        raise cv.Invalid("ipv4 需为 a.b.c.d[/prefix] 形式，如 10.144.144.66/24")
    octets = [int(m.group(i)) for i in range(1, 5)]
    if any(o > 255 for o in octets):
        raise cv.Invalid("ipv4 八位组越界")
    if m.group(5) is not None and not 0 <= int(m.group(5)) <= 32:
        raise cv.Invalid("ipv4 前缀长度需在 0-32")
    return s


def _validate_peer_uri(value):
    s = cv.string_strict(value)
    if not s.startswith("tcp://"):
        raise cv.Invalid("当前组件仅支持 tcp:// 入口，如 tcp://192.168.1.20:11010")
    if "://" in s[6:]:
        raise cv.Invalid("peer uri 格式非法")
    return s


def _validate_instance_id(value):
    """UUID 文本：忽略连字符，恰好 32 个十六进制位（与上游 parse_uuid_text 一致）。"""
    import re

    s = cv.string_strict(value)
    if not re.fullmatch(r"[0-9a-fA-F\-]{32,36}", s) or len(s.replace("-", "")) != 32:
        raise cv.Invalid("instance_id 需为 UUID（32 个十六进制位，可含连字符）")
    return s


def _validate_dhcp(value):
    """上游语义：布尔，或指定子网的 CIDR 字符串（前缀必须 ≤30）。"""
    if isinstance(value, bool):
        return value
    s = _validate_ipv4_cidr(value)
    if "/" not in s:
        raise cv.Invalid("dhcp 子网必须带前缀（如 10.126.126.0/24）")
    prefix = int(s.rsplit("/", 1)[1])
    if prefix > 30:
        raise cv.Invalid("dhcp 子网前缀需在 0-30")
    return s


CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(EasyTierComponent),
        # 以下组网参数全部可选：不填则等待 web 页面配置（NVS 持久化）
        cv.Optional(CONF_NETWORK_NAME): cv.string_strict,
        cv.Optional(CONF_NETWORK_SECRET): cv.string_strict,
        cv.Optional(CONF_PEER): cv.All(cv.ensure_list, [cv.Length(min=1), _validate_peer_uri]),
        cv.Optional(CONF_HOSTNAME): cv.string_strict,
        cv.Optional(CONF_INSTANCE_NAME): cv.string_strict,
        cv.Optional(CONF_INSTANCE_ID): _validate_instance_id,
        cv.Optional(CONF_IPV4): _validate_ipv4_cidr,
        # 上游语义：布尔（true=全自动）或子网 CIDR 字符串；与 ipv4 同时给出时 ipv4 优先
        cv.Optional(CONF_DHCP): _validate_dhcp,
        cv.Optional(CONF_MTU, default=1380): cv.int_range(min=576, max=1380),
        cv.Optional(CONF_ENABLE_ENCRYPTION, default=True): cv.boolean,
        # 上游 Kconfig EASYTIER_ESP_MAX_CONNECTED_PEERS（1..8，默认 6）。
        # 每个连接槽约 12 KiB TCP 收发缓冲；单入口组网 2 槽足够，省内存
        cv.Optional(CONF_MAX_CONNECTED_PEERS, default=2): cv.int_range(min=1, max=8),
        # ---- 以下全部对应上游 Kconfig，可选项；不填 = 上游默认 ----
        cv.Optional(CONF_LOG_LEVEL): cv.enum(
            {
                "closed": "CONFIG_EASYTIER_ESP_LOG_CLOSED",
                "error": "CONFIG_EASYTIER_ESP_LOG_ERROR",
                "warning": "CONFIG_EASYTIER_ESP_LOG_WARNING",
                "info": "CONFIG_EASYTIER_ESP_LOG_INFO",
                "debug": "CONFIG_EASYTIER_ESP_LOG_DEBUG",
            },
            lower=True,
        ),
        cv.Optional(CONF_RPC_MAX_TRANSACTIONS): cv.int_range(min=1, max=16),
        cv.Optional(CONF_RPC_REASSEMBLY_SLOTS): cv.int_range(min=1, max=8),
        cv.Optional(CONF_IO_TASK_STACK): cv.int_range(min=2048, max=32768),
        cv.Optional(CONF_PROTO_TASK_STACK): cv.int_range(min=4096, max=65536),
        cv.Optional(CONF_DATA_TASK_STACK): cv.int_range(min=2048, max=32768),
        cv.Optional(CONF_IO_TASK_PRIORITY): cv.int_range(min=1, max=24),
        cv.Optional(CONF_PROTO_TASK_PRIORITY): cv.int_range(min=1, max=24),
        cv.Optional(CONF_DATA_TASK_PRIORITY): cv.int_range(min=1, max=24),
        cv.Optional(CONF_QUEUE_RX_CTRL_DEPTH): cv.int_range(min=1, max=32),
        cv.Optional(CONF_QUEUE_TX_DEPTH): cv.int_range(min=1, max=32),
        cv.Optional(CONF_QUEUE_RX_DATA_DEPTH): cv.int_range(min=1, max=32),
        cv.Optional(CONF_QUEUE_SMALL_DEPTH): cv.int_range(min=1, max=32),
        cv.Optional(CONF_QUEUE_NETIF_DEPTH): cv.int_range(min=1, max=64),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    import os

    # ESPHOME_EASYTIER_ALLOW_ANY_IDF=1 仅用于无 IDF 6.1 环境下验证代码生成，正常使用勿设
    if os.environ.get("ESPHOME_EASYTIER_ALLOW_ANY_IDF") != "1" and idf_version() < cv.Version(6, 1, 0):
        raise cv.Invalid(
            "easytier 上游组件要求 ESP-IDF >= 6.1；"
            "请升级到 ESPHome 2026.12.0+（该版本起 IDF 6.1.1 为默认框架），"
            "或在 esp32.framework.version 显式指定 6.1.1"
        )

    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)

    # 上游 easytier-esp 源码 vendor 在本组件 etcore/ 子目录。ESPHome 外部组件
    # 只复制组件目录一层的源文件，深嵌套的 etcore 不会进构建，因此这里主动
    # 拷贝到构建目录 src/etcore/（src 组件的 GLOB_RECURSE 会自动编译全部
    # .cpp/.c），并为远端构建把每个文件注册进 bundle。
    from esphome.bundle import add_bundle_file
    from esphome.helpers import copy_file_if_changed, walk_files

    from pathlib import Path as _Path

    etcore_dir = _Path(__file__).parent / "etcore"
    for p in sorted(walk_files(etcore_dir)):
        rel = p.relative_to(etcore_dir.parent)  # etcore/<相对路径>
        dst = CORE.relative_src_path(*rel.parts)
        copy_file_if_changed(p, dst)
        add_bundle_file(p)

    # 头文件搜索路径：公开 API 头、vendored 内部头、tomlc17
    add_src_cmake(
        'target_include_directories(${COMPONENT_LIB} PUBLIC '
        '"${CMAKE_CURRENT_SOURCE_DIR}/etcore/include" '
        '"${CMAKE_CURRENT_SOURCE_DIR}/etcore/src" '
        '"${CMAKE_CURRENT_SOURCE_DIR}/etcore/third_party/tomlc17")\n'
        # 公开头用了 C++20 类型（对齐上游组件 CMakeLists）
        'target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)\n'
        # vendored C 解析器不接收 C++ 告警（对齐上游 -w）
        'set_source_files_properties('
        '"${CMAKE_CURRENT_SOURCE_DIR}/etcore/third_party/tomlc17/tomlc17.c" '
        'PROPERTIES COMPILE_OPTIONS "-w")'
    )

    # ---- sdkconfig（依据上游 sdkconfig.defaults 与 Kconfig 说明） ----
    # TOML 递归下降解析需要大栈（上游示例把主任务栈提到 8192）
    add_idf_sdkconfig_option("CONFIG_ESP_MAIN_TASK_STACK_SIZE", 8192)
    # 上游要求 24：6 个连接槽 + 应用 socket + lwIP 内部占用
    add_idf_sdkconfig_option("CONFIG_LWIP_MAX_SOCKETS", 24)
    # 堆分配路由到 PSRAM：上游"大块分配会落到 PSRAM"依赖此选项。
    # 没有它时 92 KiB Context、12 KiB/槽 TCP 缓冲全落内部 RAM，
    # 会导致后续任务栈创建失败（ESP_ERR_NO_MEM 0x101）。
    # ≤4 KiB 的分配保留内部 RAM（PSRAM 访问慢，小对象走内部更快）
    add_idf_sdkconfig_option("CONFIG_SPIRAM_USE_MEMMAP", False)
    add_idf_sdkconfig_option("CONFIG_SPIRAM_USE_CAPS_ALLOC", False)
    add_idf_sdkconfig_option("CONFIG_SPIRAM_USE_MALLOC", True)
    add_idf_sdkconfig_option("CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL", 4096)
    # WiFi/lwIP 动态缓冲也优先 PSRAM，进一步释放内部 RAM
    add_idf_sdkconfig_option("CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP", True)
    # 同时连接的入口数上限（每槽约 12 KiB TCP 缓冲，现走 PSRAM）
    # vendored 核心用 `#if defined(CONFIG_EASYTIER_ESP_*)` 读取调优项；
    # vendor 后无 Kconfig 载体，改为全局编译宏注入（IDF 构建下进 COMPILE_OPTIONS）
    cg.add_build_flag(f"-DCONFIG_EASYTIER_ESP_MAX_CONNECTED_PEERS={config[CONF_MAX_CONNECTED_PEERS]}")

    # ---- 其余上游 Kconfig 项：仅当用户显式给出时写入，否则沿用上游默认 ----
    KCONFIG_INT = {
        CONF_RPC_MAX_TRANSACTIONS: "CONFIG_EASYTIER_ESP_RPC_MAX_TRANSACTIONS",
        CONF_RPC_REASSEMBLY_SLOTS: "CONFIG_EASYTIER_ESP_RPC_REASSEMBLY_SLOTS",
        CONF_IO_TASK_STACK: "CONFIG_EASYTIER_ESP_IO_TASK_STACK",
        CONF_PROTO_TASK_STACK: "CONFIG_EASYTIER_ESP_PROTO_TASK_STACK",
        CONF_DATA_TASK_STACK: "CONFIG_EASYTIER_ESP_DATA_TASK_STACK",
        CONF_IO_TASK_PRIORITY: "CONFIG_EASYTIER_ESP_IO_TASK_PRIORITY",
        CONF_PROTO_TASK_PRIORITY: "CONFIG_EASYTIER_ESP_PROTO_TASK_PRIORITY",
        CONF_DATA_TASK_PRIORITY: "CONFIG_EASYTIER_ESP_DATA_TASK_PRIORITY",
        CONF_QUEUE_RX_CTRL_DEPTH: "CONFIG_EASYTIER_ESP_QUEUE_RX_CTRL_DEPTH",
        CONF_QUEUE_TX_DEPTH: "CONFIG_EASYTIER_ESP_QUEUE_TX_DEPTH",
        CONF_QUEUE_RX_DATA_DEPTH: "CONFIG_EASYTIER_ESP_QUEUE_RX_DATA_DEPTH",
        CONF_QUEUE_SMALL_DEPTH: "CONFIG_EASYTIER_ESP_QUEUE_SMALL_DEPTH",
        CONF_QUEUE_NETIF_DEPTH: "CONFIG_EASYTIER_ESP_QUEUE_NETIF_DEPTH",
    }
    for conf_key, kconfig_key in KCONFIG_INT.items():
        if conf_key in config:
            cg.add_build_flag(f"-D{kconfig_key}={config[conf_key]}")
    if CONF_LOG_LEVEL in config:
        # choice 类型：置位选中的等级（`#if defined()` 判定）
        cg.add_build_flag(f"-D{config[CONF_LOG_LEVEL]}=1")

    cg.add(var.set_network_name(config.get(CONF_NETWORK_NAME, "")))
    cg.add(var.set_network_secret(config.get(CONF_NETWORK_SECRET, "")))
    cg.add(var.set_peers(config.get(CONF_PEER, [])))
    if CONF_HOSTNAME in config:
        cg.add(var.set_hostname(config[CONF_HOSTNAME]))
    if CONF_INSTANCE_NAME in config:
        cg.add(var.set_instance_name(config[CONF_INSTANCE_NAME]))
    if CONF_INSTANCE_ID in config:
        cg.add(var.set_instance_id(config[CONF_INSTANCE_ID]))
    if CONF_IPV4 in config:
        cg.add(var.set_static_ipv4(config[CONF_IPV4]))
    if CONF_DHCP in config:
        if isinstance(config[CONF_DHCP], bool):
            cg.add(var.set_dhcp(config[CONF_DHCP]))
        else:
            cg.add(var.set_dhcp(True))
            cg.add(var.set_dhcp_subnet(config[CONF_DHCP]))
    cg.add(var.set_mtu(config[CONF_MTU]))
    cg.add(var.set_enable_encryption(config[CONF_ENABLE_ENCRYPTION]))
