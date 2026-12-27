import esphome.codegen as cg
from esphome.components import switch
import esphome.config_validation as cv
from esphome.const import ENTITY_CATEGORY_CONFIG

from .. import CONF_HAME_AT_ID, HameAtComponent, hame_at_ns

DEPENDENCIES = ["hame_at"]

CloudSwitch = hame_at_ns.class_("CloudSwitch", switch.Switch, cg.Component)

BluetoothSwitch = hame_at_ns.class_("BluetoothSwitch", switch.Switch, cg.Component)

CONF_CLOUD = "cloud"
CONF_BLUETOOTH = "bluetooth"

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(CONF_HAME_AT_ID): cv.use_id(HameAtComponent),
        cv.Optional(CONF_CLOUD): switch.switch_schema(
            CloudSwitch,
            icon="mdi:cloud-sync",
            entity_category=ENTITY_CATEGORY_CONFIG,
            default_restore_mode="RESTORE_DEFAULT_ON",
        ).extend(cv.COMPONENT_SCHEMA),
        # Off: only for `ble_window` after a start.
        cv.Optional(CONF_BLUETOOTH): switch.switch_schema(
            BluetoothSwitch,
            icon="mdi:bluetooth",
            entity_category=ENTITY_CATEGORY_CONFIG,
            default_restore_mode="RESTORE_DEFAULT_ON",
        ).extend(cv.COMPONENT_SCHEMA),
    }
)


async def to_code(config):
    parent = await cg.get_variable(config[CONF_HAME_AT_ID])
    for key in (CONF_CLOUD, CONF_BLUETOOTH):
        if conf := config.get(key):
            sw = await switch.new_switch(conf)
            await cg.register_component(sw, conf)
            await cg.register_parented(sw, parent)
