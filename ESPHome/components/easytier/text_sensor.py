import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import text_sensor
from esphome.const import ENTITY_CATEGORY_DIAGNOSTIC

from . import EasyTierComponent, CONF_EASYTIER_ID

CODEOWNERS = []

CONF_STATE = "state"
CONF_VIRTUAL_IP = "virtual_ip"
CONF_LAST_ERROR = "last_error"
CONF_ROUTES = "routes"

# cv.GenerateID(专用键) + cv.use_id(父类)：easytier_id 省略时自动绑定
# 唯一声明的 easytier 组件（同 esp32_ble_tracker 上游模式）
CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_EASYTIER_ID): cv.use_id(EasyTierComponent),
        cv.Optional(CONF_STATE): text_sensor.text_sensor_schema(
            icon="mdi:lan-connect",
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
        cv.Optional(CONF_VIRTUAL_IP): text_sensor.text_sensor_schema(
            icon="mdi:ip-network",
        ),
        cv.Optional(CONF_LAST_ERROR): text_sensor.text_sensor_schema(
            icon="mdi:alert-circle-outline",
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
        cv.Optional(CONF_ROUTES): text_sensor.text_sensor_schema(
            icon="mdi:routes",
            entity_category=ENTITY_CATEGORY_DIAGNOSTIC,
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_EASYTIER_ID])
    if CONF_STATE in config:
        sens = await text_sensor.new_text_sensor(config[CONF_STATE])
        cg.add(parent.set_state_text_sensor(sens))
    if CONF_VIRTUAL_IP in config:
        sens = await text_sensor.new_text_sensor(config[CONF_VIRTUAL_IP])
        cg.add(parent.set_virtual_ip_text_sensor(sens))
    if CONF_LAST_ERROR in config:
        sens = await text_sensor.new_text_sensor(config[CONF_LAST_ERROR])
        cg.add(parent.set_last_error_text_sensor(sens))
    if CONF_ROUTES in config:
        sens = await text_sensor.new_text_sensor(config[CONF_ROUTES])
        cg.add(parent.set_routes_text_sensor(sens))
