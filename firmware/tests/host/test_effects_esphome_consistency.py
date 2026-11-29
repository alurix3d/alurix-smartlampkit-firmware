# SPDX-License-Identifier: GPL-3.0-only
"""
Alurix Smart Lamp Kit — ESPHome/Shared Effects Consistency Test (BUG-113)

REQ §3.3: The lamp offers the same named effects on every firmware.

ESPHome re-implements every effect as YAML/lambda code — a completely separate
codebase from the shared C library (effects_engine.c) used by Custom Wi-Fi and
Zigbee. Nothing at build time ties the two together, so a developer can rename,
add or drop an effect on one side without noticing the other.

This suite is the same "golden file" pattern as test_thermal_esphome_consistency.c:
it parses both sources and CI-gates divergence on the properties that ARE
comparable across the two implementations:

  1. The set of user-facing effect names (spelling included — HA automations
     reference effects by exact name).
  2. Which effects accept a user-set colour (color_user_settable in the C
     metadata table; in ESPHome, rainbow and the hardcoded-colour candle
     lambda ignore the user colour).

Parameter-level equality (speed/intensity vs. transition_length etc.) is NOT
asserted: the two engines use different parameter spaces and different
algorithms by design (e.g. fx_candle is W-dominant amber; the ESPHome candle
lambda is R-dominant orange). There is no defined mapping to compare against —
documented here so nobody mistakes this suite for pixel-equivalence coverage.
"""

import os
import re
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE_C = os.path.join(HERE, "..", "..", "shared", "src", "effects_engine.c")
ESPHOME_YAML = os.path.join(
    HERE, "..", "..", "esphome", "alurix-smart-lamp-kit.yaml")

# User-facing effects. EFFECT_SOLID is "None" in the HA effect picker and
# EFFECT_RAW is the internal pixel-API mode — neither appears in the YAML.
C_INTERNAL_EFFECTS = {"Solid", "Raw"}

# Effects whose colour the user cannot set, mirrored from the C metadata
# table. If this golden set changes, update BOTH implementations and this
# test in the same commit.
EXPECTED_COLOR_LOCKED = {"Color Cycle", "Candle"}

# ESPHome effect platforms that ignore the light's current colour: the
# rainbow generates its own hues; an addressable_lambda that constructs
# Color(...) literals hardcodes its palette.
YAML_COLOR_LOCKED_TYPES = {"addressable_rainbow"}


def _read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def parse_c_effects():
    """Return {name: color_user_settable} from effects_engine.c."""
    src = _read(ENGINE_C)

    names_block = re.search(
        r"s_effect_names\[EFFECT_COUNT\]\s*=\s*\{(.*?)\};", src, re.S)
    meta_block = re.search(
        r"s_effect_meta\[EFFECT_COUNT\]\s*=\s*\{(.*?)\};", src, re.S)
    if not names_block or not meta_block:
        raise AssertionError(
            "Could not locate s_effect_names/s_effect_meta in effects_engine.c "
            "— the table layout changed; update this parser.")

    names = dict(re.findall(
        r"\[EFFECT_(\w+)\]\s*=\s*\"([^\"]+)\"", names_block.group(1)))
    settable = dict(re.findall(
        r"\[EFFECT_(\w+)\]\s*=\s*\{[^}]*color_user_settable\s*=\s*(true|false)",
        meta_block.group(1)))

    if set(names) != set(settable):
        raise AssertionError(
            f"effects_engine.c name/meta tables disagree: "
            f"{set(names) ^ set(settable)}")

    return {names[k]: settable[k] == "true" for k in names}


def parse_yaml_effects():
    """Return {name: platform_type} for the light's effects in the YAML."""
    src = _read(ESPHOME_YAML)
    effects = dict(
        (m.group(2), m.group(1))
        for m in re.finditer(
            r"-\s+(\w+):\s*\n\s+name:\s+\"([^\"]+)\"", src)
    )
    if not effects:
        raise AssertionError(
            "No effects parsed from alurix-smart-lamp-kit.yaml — the effect "
            "block layout changed; update this parser.")
    return effects


def yaml_candle_is_color_locked(yaml_src):
    """True if the Candle lambda hardcodes its palette via Color(...) literals."""
    candle = re.search(
        r"-\s+addressable_lambda:\s*\n\s+name:\s+\"Candle\"(.*?)(?=\n\s{6}-\s|\nbinary_sensor:)",
        yaml_src, re.S)
    if not candle:
        return False
    return bool(re.search(r"Color\([^)]*\)", candle.group(1)))


class TestEffectNameConsistency(unittest.TestCase):
    """BUG-113: the user-facing effect name sets must match exactly."""

    def test_effect_name_sets_match(self):
        c_effects = parse_c_effects()
        yaml_effects = parse_yaml_effects()

        c_user_facing = set(c_effects) - C_INTERNAL_EFFECTS
        yaml_names = set(yaml_effects)

        self.assertEqual(
            c_user_facing, yaml_names,
            "\nEffect name sets diverged between effects_engine.c and the "
            "ESPHome YAML.\n"
            f"  only in C:    {sorted(c_user_facing - yaml_names)}\n"
            f"  only in YAML: {sorted(yaml_names - c_user_facing)}\n"
            "HA automations reference effects by exact name — update both "
            "sides in the same commit.")

    def test_c_internal_effects_still_exist(self):
        """Guards the parser: Solid and Raw must exist in the C table."""
        c_effects = parse_c_effects()
        for name in C_INTERNAL_EFFECTS:
            self.assertIn(name, c_effects,
                          f"'{name}' missing from effects_engine.c — if it was "
                          "renamed, update C_INTERNAL_EFFECTS here.")


class TestColorSettabilityConsistency(unittest.TestCase):
    """BUG-113: which effects ignore the user colour must agree."""

    def test_c_color_locked_matches_golden(self):
        c_effects = parse_c_effects()
        c_locked = {n for n, settable in c_effects.items()
                    if not settable} - C_INTERNAL_EFFECTS
        self.assertEqual(
            EXPECTED_COLOR_LOCKED, c_locked,
            "color_user_settable flags in effects_engine.c changed — update "
            "EXPECTED_COLOR_LOCKED here AND verify the ESPHome effect "
            "implementations agree.")

    def test_yaml_color_locked_matches_golden(self):
        yaml_effects = parse_yaml_effects()
        yaml_src = _read(ESPHOME_YAML)

        locked = {name for name, typ in yaml_effects.items()
                  if typ in YAML_COLOR_LOCKED_TYPES}
        if yaml_candle_is_color_locked(yaml_src):
            locked.add("Candle")

        self.assertEqual(
            EXPECTED_COLOR_LOCKED, locked,
            "\nThe set of colour-locked effects in the ESPHome YAML no longer "
            "matches the shared C metadata table.\n"
            f"  expected locked: {sorted(EXPECTED_COLOR_LOCKED)}\n"
            f"  YAML locked:     {sorted(locked)}\n"
            "A colour-locked effect on one firmware that accepts colour on "
            "another is a visible cross-firmware inconsistency.")


if __name__ == "__main__":
    unittest.main()
