import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import switch
from esphome.const import CONF_ID

from . import easytier_ns, EasyTierComponent, CONF_EASYTIER_ID

CODEOWNERS = []

EasyTierSwitch = easytier_ns.class_(
    "EasyTierSwitch", switch.Switch, cg.Parented.template(EasyTierComponent)
)

# 参考 esp32_ble_tracker/ble_device_base 的上游写法：
# cv.GenerateID(专用键) + cv.use_id(父类) —— yaml 省略 easytier_id 时
# ESPHome 的 ID 解析阶段自动绑定唯一声明的 easytier 组件
CONFIG_SCHEMA = switch.switch_schema(EasyTierSwitch, icon="mdi:vpn").extend(
    {
        cv.GenerateID(CONF_EASYTIER_ID): cv.use_id(EasyTierComponent),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_EASYTIER_ID])
    sw = await switch.new_switch(config)
    cg.add(sw.set_parent(parent))
