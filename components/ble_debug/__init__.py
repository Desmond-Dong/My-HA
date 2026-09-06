"""BLE 调试工具组件。

通过 ESPHome 原生 Web 界面实现 BLE 扫描、连接、服务发现、读/写/Notify，
功能对标 https://ble.doiot.cn/ 。
"""
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import esp32_ble_client, esp32_ble_tracker
from esphome.components import switch, text_sensor, time
from esphome.const import CONF_ID

DEPENDENCIES = ["esp32_ble_tracker"]
AUTO_LOAD = ["esp32_ble_client", "web_server_base", "text_sensor", "switch", "time"]

CONF_STATUS_SENSOR = "status_sensor"
CONF_SCAN_SENSOR = "scan_results_sensor"
CONF_SERVICES_SENSOR = "services_sensor"
CONF_TERMINAL_SENSOR = "terminal_sensor"
CONF_NOTIFY_SWITCH = "notify_switch"
CONF_TIME_ID = "time_id"

ble_debug_ns = cg.esphome_ns.namespace("ble_debug")
BleDebugTool = ble_debug_ns.class_("BleDebugTool", esp32_ble_client.BLEClientBase)

CONFIG_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(CONF_ID): cv.declare_id(BleDebugTool),
            cv.Optional(CONF_STATUS_SENSOR): cv.use_id(text_sensor.TextSensor),
            cv.Optional(CONF_SCAN_SENSOR): cv.use_id(text_sensor.TextSensor),
            cv.Optional(CONF_SERVICES_SENSOR): cv.use_id(text_sensor.TextSensor),
            cv.Optional(CONF_TERMINAL_SENSOR): cv.use_id(text_sensor.TextSensor),
            cv.Optional(CONF_NOTIFY_SWITCH): cv.use_id(switch.Switch),
            cv.Optional(CONF_TIME_ID): cv.use_id(time.RealTimeClock),
        }
    )
    .extend(esp32_ble_tracker.ESP_BLE_DEVICE_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    # 注册为 BLE client，同时启用完整 ESPBTDevice 解析（名称/服务UUID等）
    await esp32_ble_tracker.register_client(var, config)

    if status_sensor := config.get(CONF_STATUS_SENSOR):
        cg.add(var.set_status_sensor(await cg.get_variable(status_sensor)))
    if scan_sensor := config.get(CONF_SCAN_SENSOR):
        cg.add(var.set_scan_sensor(await cg.get_variable(scan_sensor)))
    if services_sensor := config.get(CONF_SERVICES_SENSOR):
        cg.add(var.set_services_sensor(await cg.get_variable(services_sensor)))
    if terminal_sensor := config.get(CONF_TERMINAL_SENSOR):
        cg.add(var.set_terminal_sensor(await cg.get_variable(terminal_sensor)))
    if notify_switch := config.get(CONF_NOTIFY_SWITCH):
        cg.add(var.set_notify_switch(await cg.get_variable(notify_switch)))
    if time_id := config.get(CONF_TIME_ID):
        cg.add(var.set_time_source(await cg.get_variable(time_id)))
