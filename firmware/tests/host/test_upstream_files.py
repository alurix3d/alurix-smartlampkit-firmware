#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Host tests for the upstream/ device-recognition files (BUG-45).

Two things keep those files honest until they are submitted at open-source
launch: the Z2M converter must stay syntactically valid JavaScript (ESM —
exactly how Zigbee2MQTT 2.x loads external converters), and every identity
string in it must be the one the zigbee firmware actually advertises
(zb_identity.h / main.c). A converter that drifts from the firmware is
worse than none — it would merge upstream and then never match a device.
"""

import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
CONVERTER = os.path.join(REPO, "upstream", "zigbee2mqtt", "alurix_lamp.js")
README = os.path.join(REPO, "upstream", "README.md")
ZB_IDENTITY = os.path.join(REPO, "firmware", "zigbee", "src", "zb_identity.h")
ZB_MAIN = os.path.join(REPO, "firmware", "zigbee", "src", "main.c")
COLOR_MATH = os.path.join(REPO, "firmware", "shared", "include",
                          "color_math.h")

NODE = shutil.which("node")


def _read(path):
    with open(path) as f:
        return f.read()


class ConverterSyntaxTest(unittest.TestCase):
    @unittest.skipUnless(NODE, "node not installed on this host")
    def test_converter_is_valid_esm_javascript(self):
        """`node --check` on an .mjs copy — ESM is how Z2M 2.x loads
        external converters, and --check only parses .js as CommonJS."""
        with tempfile.TemporaryDirectory() as td:
            mjs = os.path.join(td, "alurix_lamp.mjs")
            shutil.copyfile(CONVERTER, mjs)
            proc = subprocess.run([NODE, "--check", mjs],
                                  capture_output=True, text=True)
            self.assertEqual(proc.returncode, 0,
                             f"converter fails node --check:\n{proc.stderr}")


class ConverterIdentityTest(unittest.TestCase):
    """The converter's strings versus the firmware's own (BUG-153 identity
    is permanent; the converter merely repeats it and must repeat it
    exactly)."""

    def setUp(self):
        self.converter = _read(CONVERTER)
        self.identity = _read(ZB_IDENTITY)
        self.main_c = _read(ZB_MAIN)

    def test_model_identifier_matches_firmware(self):
        m = re.search(r'#define\s+ALURIX_ZB_MODEL_IDENTIFIER\s+"([^"]+)"',
                      self.identity)
        self.assertIsNotNone(m, "zb_identity.h model identifier not found")
        model_id = m.group(1)
        self.assertIn(f'zigbeeModel: ["{model_id}"]', self.converter)
        self.assertIn(f'modelID: "{model_id}"', self.converter)

    def test_manufacturer_name_matches_firmware(self):
        # main.c: #define MANUFACTURER_NAME "\x06" "Alurix" (ZCL Pascal
        # string — the length byte is not part of the advertised name).
        m = re.search(
            r'#define\s+MANUFACTURER_NAME\s+"\\x[0-9a-fA-F]{2}"\s+"([^"]+)"',
            self.main_c)
        self.assertIsNotNone(m, "main.c MANUFACTURER_NAME not found")
        name = m.group(1)
        self.assertIn(f'manufacturerName: "{name}"', self.converter)
        self.assertIn(f'vendor: "{name}"', self.converter)

    def test_ct_range_matches_firmware_mireds(self):
        """CT range in the converter equals the firmware's physical
        min/max mired macros — CT_MIRED_MIN/MAX live in
        firmware/shared/include/color_math.h and the match is MANDATORY:
        if the macros ever move or vanish this fails rather than silently
        checking the converter against a hand-typed copy of itself."""
        color_math = _read(COLOR_MATH)
        values = {}
        for macro in ("CT_MIRED_MIN", "CT_MIRED_MAX"):
            m = re.search(rf"#define\s+{macro}\s+(\d+)", color_math)
            self.assertIsNotNone(
                m, f"{macro} not found in color_math.h — if it moved, "
                   f"point this test at its new home")
            values[macro] = int(m.group(1))
        self.assertIn(
            f"range: [{values['CT_MIRED_MIN']}, {values['CT_MIRED_MAX']}]",
            self.converter,
            "converter CT range drifted from the firmware's "
            "CT_MIRED_MIN/CT_MIRED_MAX")

    def test_ota_enabled(self):
        """`ota: true` — Z2M keys index lookups to the manufacturerCode /
        imageType the device reports (0xFA2C/0x1010, zb_identity.h)."""
        self.assertIn("ota: true", self.converter)

    def test_color_modes_match_capabilities(self):
        """color_capabilities 0x19 = HS + XY + CT → xy and hs modes plus
        colorTemp in the converter."""
        self.assertIn('modes: ["xy", "hs"]', self.converter)
        self.assertIn("colorTemp", self.converter)

    def test_readme_documents_external_converter_use(self):
        """The beta instructions must be the WORKING Z2M 2.x mechanism:
        the file auto-loads from the data dir's external_converters/
        directory (the config-list option was removed in Z2M 2.0), and
        since Z2M 2.11 `enable_external_js: true` must be set or nothing
        loads at all."""
        readme = _read(README)
        self.assertIn("external_converters/alurix_lamp.js", readme,
                      "instructions must place the file in the "
                      "auto-loaded external_converters/ directory")
        self.assertIn("enable_external_js: true", readme,
                      "instructions must set enable_external_js "
                      "(external JS is off by default since Z2M 2.11)")
        # The no-quirk verdict is recorded, not silently absent
        self.assertIn("no zha-device-handlers quirk is needed",
                      readme.lower())


class ConverterHerdsmanLoadTest(unittest.TestCase):
    """Loads alurix_lamp.js into the real zigbee-herdsman-converters package
    (BUG-464). Skips cleanly when node/npm are absent or in the exported public
    snapshot where firmware/tests/host/z2m-converter/ is omitted."""

    Z2M_CONVERTER_DIR = os.path.join(HERE, "z2m-converter")

    @unittest.skipUnless(
        os.path.isdir(os.path.join(HERE, "z2m-converter")),
        "z2m-converter harness not present in this checkout",
    )
    @unittest.skipUnless(
        NODE and shutil.which("npm"),
        "node/npm not installed on this host",
    )
    def test_converter_loads_in_zigbee_herdsman_converters(self):
        npm = shutil.which("npm")
        node_modules = os.path.join(self.Z2M_CONVERTER_DIR, "node_modules")
        if not os.path.isdir(node_modules):
            install = subprocess.run(
                [npm, "ci", "--no-fund", "--no-audit"],
                cwd=self.Z2M_CONVERTER_DIR,
                capture_output=True,
                text=True,
            )
            self.assertEqual(
                install.returncode,
                0,
                f"npm ci failed in z2m-converter:\n{install.stderr or install.stdout}",
            )
        proc = subprocess.run(
            [NODE, "--test", "converter.test.mjs"],
            cwd=self.Z2M_CONVERTER_DIR,
            capture_output=True,
            text=True,
        )
        self.assertEqual(
            proc.returncode,
            0,
            f"zigbee-herdsman-converters validation failed:\n{proc.stderr or proc.stdout}",
        )


if __name__ == "__main__":
    unittest.main()
