# SPDX-License-Identifier: GPL-3.0-only
# Smart Lamp LittleFS mount — ESPHome External Component (BUG-281)
#
# ESPHome's ESP-IDF framework ships no LittleFS component and nothing in the
# YAML ever registered one, so /littlefs/events.log (the persistent event log
# the C firmwares share, REQ §13.3) was never mounted on the ESPHome build:
# every esphome_event_log_write() since BUG-132 silently no-op'd on every
# board. This component pulls in the same managed IDF component the C
# firmwares use (joltwallet/littlefs, see custom-wifi/src/idf_component.yml)
# and mounts the `littlefs` partition before any other component runs.

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components.esp32 import add_idf_component
from esphome.const import CONF_ID

CODEOWNERS = []
DEPENDENCIES = ["esp32"]

lamp_littlefs_ns = cg.esphome_ns.namespace("lamp_littlefs")
LampLittleFS = lamp_littlefs_ns.class_("LampLittleFS", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(LampLittleFS),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    # Same major as the C firmwares' pin (^1.14.0) so the on-flash format is
    # identical whichever firmware last wrote the partition.
    add_idf_component(name="joltwallet/littlefs", ref="^1.14.0")
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
