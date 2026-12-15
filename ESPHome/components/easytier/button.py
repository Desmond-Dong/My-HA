import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import button
from esphome.const import ENTITY_CATEGORY_DIAGNOSTIC

from . import easytier_ns, EasyTierComponent, CONF_EASYTIER_ID

CODEOWNERS = []

EasyTierRestartButton = easytier_ns.class_(
    "EasyTierRestartButton", button.Button, cg.Parented.template(EasyTierComponent)
)

# 按下后用当前生效配置重建 EasyTier 实例（等价于 web 配置页的"重启组网"）
CONFIG_SCHEMA = button.button_schema(
    EasyTierRestartButton, icon="mdi:restart", entity_category=ENTITY_CATEGORY_DIAGNOSTIC
).extend(
    {
        cv.GenerateID(CONF_EASYTIER_ID): cv.use_id(EasyTierComponent),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_EASYTIER_ID])
    btn = await button.new_button(config)
    cg.add(btn.set_parent(parent))
