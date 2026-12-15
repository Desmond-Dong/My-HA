import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import sensor
from esphome.const import (
    ICON_COUNTER,
    ENTITY_CATEGORY_DIAGNOSTIC,
    STATE_CLASS_TOTAL_INCREASING,
    STATE_CLASS_MEASUREMENT,
)

from . import EasyTierComponent, CONF_EASYTIER_ID

CODEOWNERS = []

CONF_DIRECT_PEERS = "direct_peers"
CONF_REACHABLE_ROUTES = "reachable_routes"
CONF_DROPPED_PACKETS = "dropped_packets"
CONF_PEER_ID = "peer_id"

# cv.GenerateID(专用键) + cv.use_id(父类)：easytier_id 省略时自动绑定
# 唯一声明的 easytier 组件（同 esp32_ble_tracker 上游模式）
CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_EASYTIER_ID): cv.use_id(EasyTierComponent),
        cv.Optional(CONF_DIRECT_PEERS): sensor.sensor_schema(
            unit_of_measurement="个",
            icon="mdi:hub-outline",
            accuracy_decimals=0,
            state_class=STATE_CLASS_MEASUREMENT,
        ),
        cv.Optional(CONF_REACHABLE_ROUTES): sensor.sensor_schema(
            unit_of_measurement="条",
            icon="mdi:routes",
            accuracy_decimals=0,
            state_class=STATE_CLASS_MEASUREMENT,
        ),
        cv.Optional(CONF_DROPPED_PACKETS): sensor.sensor_schema(
            unit_of_measurement="packets",
            icon=ICON_COUNTER,
            accuracy_decimals=0,
            state_class=STATE_CLASS_TOTAL_INCREASING,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
        cv.Optional(CONF_PEER_ID): sensor.sensor_schema(
            icon="mdi:identifier",
            accuracy_decimals=0,
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_EASYTIER_ID])
    if CONF_DIRECT_PEERS in config:
        sens = await sensor.new_sensor(config[CONF_DIRECT_PEERS])
        cg.add(parent.set_direct_peers_sensor(sens))
    if CONF_REACHABLE_ROUTES in config:
        sens = await sensor.new_sensor(config[CONF_REACHABLE_ROUTES])
        cg.add(parent.set_reachable_routes_sensor(sens))
    if CONF_DROPPED_PACKETS in config:
        sens = await sensor.new_sensor(config[CONF_DROPPED_PACKETS])
        cg.add(parent.set_dropped_packets_sensor(sens))
    if CONF_PEER_ID in config:
        sens = await sensor.new_sensor(config[CONF_PEER_ID])
        cg.add(parent.set_peer_id_sensor(sens))
