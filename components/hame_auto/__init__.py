"""One firmware for every Hame/Marstek device with an FC41D.

Detects the device (its type is in its MQTT topics) and shows the entities of
that model. The models are described in families/, packed into flash tables by
table.py and read by profile.cpp. To describe a device in YAML instead, use
hame_device.
"""

import importlib

import esphome.codegen as cg
from esphome.components import text_sensor
import esphome.config_validation as cv
from esphome.const import CONF_ID, CONF_MODEL, CONF_TYPE, ENTITY_CATEGORY_DIAGNOSTIC
from esphome.core import CORE, app_lists
from esphome.core.entity_helpers import register_device_class, register_icon, register_unit_of_measurement

from . import table

CODEOWNERS = ["@tomquist"]
DEPENDENCIES = ["hame_at"]
AUTO_LOAD = table.KINDS

CONF_HAME_AT_ID = "hame_at_id"
CONF_FAMILIES = "families"
CONF_EXTRAS = "extras"

FAMILY_FILES = ["b2500", "venus", "venus_mini", "jupiter", "inverter", "meters"]


def load_families(names=FAMILY_FILES):
    return [f for n in names for f in importlib.import_module(f".families.{n}", __package__).FAMILIES]


hame_auto_ns = cg.esphome_ns.namespace("hame_auto")
HameAuto = hame_auto_ns.class_("HameAuto", cg.Component)
HameAtComponent = cg.esphome_ns.namespace("hame_at").class_("HameAtComponent", cg.Component)


def _device_type(value):
    return cv.string_strict(value).upper()


def _check_families(config):
    """`type` and `extras` have to be in the families that are built in."""
    families = load_families(config[CONF_FAMILIES])
    if value := config.get(CONF_TYPE):
        known = [t.upper() for f in families for t in (*f.types, *f.aliases)]
        if value not in known and value.rsplit("-", 1)[0] not in known:
            raise cv.Invalid(
                f"'{value}' is not a device type of the selected families ({', '.join(known)}, each with a suffix "
                "like -1)", path=[CONF_TYPE])
    groups = sorted({m.optional for f in families for m in f.messages if m.optional})
    for value in config[CONF_EXTRAS]:
        if value not in groups:
            raise cv.Invalid(f"The selected families have no '{value}', only: {', '.join(groups) or 'nothing'}",
                             path=[CONF_EXTRAS])
    return config


CONFIG_SCHEMA = cv.All(
    cv.Schema({
        cv.GenerateID(): cv.declare_id(HameAuto),
        cv.GenerateID(CONF_HAME_AT_ID): cv.use_id(HameAtComponent),
        # Instead of detecting it, e.g. "HMG-50".
        cv.Optional(CONF_TYPE): cv.All(_device_type, cv.Length(max=15)),
        # Which families to build in; fewer take less flash and RAM.
        cv.Optional(CONF_FAMILIES, default=FAMILY_FILES): cv.ensure_list(cv.one_of(*FAMILY_FILES, lower=True)),
        # More sensors (cell voltages, ...), each group with its own request.
        cv.Optional(CONF_EXTRAS, default=[]): cv.ensure_list(cv.string_strict),
        # Shows what was detected.
        cv.Optional(CONF_MODEL): text_sensor.text_sensor_schema(entity_category=ENTITY_CATEGORY_DIAGNOSTIC),
    }).extend(cv.COMPONENT_SCHEMA),
    _check_families,
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_hame_at(await cg.get_variable(config[CONF_HAME_AT_ID])))
    if CONF_TYPE in config:
        cg.add(var.set_type(config[CONF_TYPE]))
    if CONF_MODEL in config:
        cg.add(var.set_model_sensor(await text_sensor.new_text_sensor(config[CONF_MODEL])))

    def used(register, define):
        def index(value):
            if value:
                cg.add_define(define)
            return register(value)

        return index

    packed = table.pack(
        load_families(config[CONF_FAMILIES]),
        config[CONF_EXTRAS],
        used(register_device_class, "USE_ENTITY_DEVICE_CLASS"),
        used(register_unit_of_measurement, "USE_ENTITY_UNIT_OF_MEASUREMENT"),
        used(register_icon, "USE_ENTITY_ICON"),
    )
    cg.add_global(cg.RawStatement("namespace esphome::hame_auto {\n" + table.c_source(packed) + "}"))
    # ESPHome's entity lists are constant, so every slot is in them; setup()
    # hides those this device does not need. add_to_list() takes a variable
    # of the generated code only, not an array's element.
    lists = app_lists._check_not_emitted("hame_auto's entities").lists
    arrays = ["SENSORS", "BINARY_SENSORS", "TEXT_SENSORS", "NUMBERS", "SELECTS", "SWITCHES", "TEXTS", "BUTTONS"]
    for kind, array in zip(table.KINDS, arrays):
        count = packed.counts.get(kind, 0)
        cg.add_define(f"HAME_AUTO_{kind.upper()}_COUNT", count)
        CORE.platform_counts[kind] += count
        lists.setdefault(app_lists.ENTITY_LISTS[kind], []).extend(
            f"&esphome::hame_auto::{array}[{i}]" for i in range(count)
        )
    cg.add_define("USE_HAME_AUTO")
