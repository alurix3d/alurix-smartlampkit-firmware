# SPDX-License-Identifier: GPL-3.0-only
# Smart Lamp Boot Validation — ESPHome External Component (BUG-140)
#
# Registers a tiny very-early-setup component whose setup() runs the SHARED
# 3-strike boot-fail counter (firmware/shared/src/lamp_boot_validate.c,
# pulled into this build via the YAML `includes:` list) and arms the shared
# 30 s counter-clear/mark-valid timer. ESPHome's own safe_mode (with
# enable_ota_rollback) still handles its mark-valid at boot_is_good_after;
# the shared timer's mark call is idempotent with it.
#
# Spec: docs/ota-architecture.md §5 (D9.1–D9.4).

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.const import CONF_ID

CODEOWNERS = []
DEPENDENCIES = ["esp32"]

boot_validate_ns = cg.esphome_ns.namespace("boot_validate")
BootValidate = boot_validate_ns.class_("BootValidate", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(BootValidate),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
