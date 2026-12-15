import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import binary_sensor

from . import EasyTierComponent, CONF_EASYTIER_ID

CODEOWNERS = []

CONF_READY = "ready"

# cv.GenerateID(专用键) + cv.use_id(父类)：easytier_id 省略时自动绑定
# 唯一声明的 easytier 组件（同 esp32_ble_tracker 上游模式）
CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_EASYTIER_ID): cv.use_id(EasyTierComponent),
        cv.Optional(CONF_READY): binary_sensor.binary_sensor_schema(
            icon="mdi:vpn",
            device_class="connectivity",
        ),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_EASYTIER_ID])
    if CONF_READY in config:
        sens = await binary_sensor.new_binary_sensor(config[CONF_READY])
        cg.add(parent.set_ready_binary_sensor(sens))
