#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""test_build_zigbee_ota.py — BUG-147: the Zigbee .ota package builder.

Byte-exact checks of the ZCL OTA upgrade file layout (ZCL spec §11.4)
produced by firmware/scripts/build_zigbee_ota.py, plus the C↔Python
identity-constant consistency gate for BUG-153 (zb_identity.h vs
manifest_dialects.py — the values are permanent, D8.2, and must never
drift between the package builder, the Z2M index, and the firmware).
"""

import json
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest

SCRIPTS = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../scripts"))
ZB_SRC = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../zigbee/src"))
sys.path.insert(0, SCRIPTS)

import build_zigbee_ota as bz  # noqa: E402
import manifest_dialects as md  # noqa: E402
from manifest_core import ManifestError  # noqa: E402

# A plausible fake app image: starts with the ESP image magic byte.
FAKE_FW = b"\xe9" + bytes(range(256)) * 4 + b"tail"


class TestOtaHeaderLayout(unittest.TestCase):
    """The 56-byte header + Upgrade Image element, field by field."""

    def setUp(self):
        self.ota = bz.build_ota_image(FAKE_FW, "v1.2.3")

    def test_total_file_size(self):
        self.assertEqual(len(self.ota), 56 + 6 + len(FAKE_FW))

    def test_file_identifier_little_endian_at_0(self):
        self.assertEqual(self.ota[0:4], b"\x1e\xf1\xee\x0b")
        self.assertEqual(struct.unpack_from("<I", self.ota, 0)[0], 0x0BEEF11E)

    def test_header_version_at_4(self):
        self.assertEqual(struct.unpack_from("<H", self.ota, 4)[0], 0x0100)

    def test_header_length_at_6_is_56(self):
        self.assertEqual(struct.unpack_from("<H", self.ota, 6)[0], 56)

    def test_field_control_at_8_is_zero(self):
        self.assertEqual(struct.unpack_from("<H", self.ota, 8)[0], 0x0000)

    def test_manufacturer_code_at_10(self):
        self.assertEqual(struct.unpack_from("<H", self.ota, 10)[0], 0xFA2C)

    def test_image_type_at_12(self):
        self.assertEqual(struct.unpack_from("<H", self.ota, 12)[0], 0x1010)

    def test_file_version_at_14_is_packed_semver(self):
        """D1.4: v1.2.3 → 0x00010203."""
        self.assertEqual(struct.unpack_from("<I", self.ota, 14)[0], 0x00010203)
        self.assertEqual(struct.unpack_from("<I", self.ota, 14)[0],
                         md.pack_file_version("v1.2.3"))

    def test_stack_version_at_18_is_zigbee_pro(self):
        self.assertEqual(struct.unpack_from("<H", self.ota, 18)[0], 0x0002)

    def test_header_string_at_20_nul_padded_32(self):
        raw = self.ota[20:52]
        self.assertEqual(len(raw), 32)
        s = raw.rstrip(b"\x00").decode("ascii")
        self.assertEqual(s, "Alurix-Lamp-01 v1.2.3")
        # Padding is NULs, not spaces or garbage
        self.assertEqual(raw[len(s):], b"\x00" * (32 - len(s)))

    def test_total_image_size_at_52_covers_whole_file(self):
        self.assertEqual(struct.unpack_from("<I", self.ota, 52)[0], len(self.ota))

    def test_upgrade_image_element_tag_at_56(self):
        self.assertEqual(struct.unpack_from("<H", self.ota, 56)[0], 0x0000)

    def test_element_length_at_58_is_payload_size(self):
        self.assertEqual(struct.unpack_from("<I", self.ota, 58)[0], len(FAKE_FW))

    def test_payload_verbatim_at_62(self):
        self.assertEqual(self.ota[62:], FAKE_FW)

    def test_parse_round_trip(self):
        h = bz.parse_ota_header(self.ota)
        self.assertEqual(h["file_id"], 0x0BEEF11E)
        self.assertEqual(h["manufacturer_code"], 0xFA2C)
        self.assertEqual(h["image_type"], 0x1010)
        self.assertEqual(h["file_version"], 0x00010203)
        self.assertEqual(h["element_tag"], 0x0000)
        self.assertEqual(h["element_length"], len(FAKE_FW))
        self.assertEqual(h["total_size"], len(self.ota))

    def test_deterministic(self):
        self.assertEqual(self.ota, bz.build_ota_image(FAKE_FW, "1.2.3"))


class TestBuilderRefusals(unittest.TestCase):
    def test_empty_firmware_refused(self):
        with self.assertRaises(ManifestError):
            bz.build_ota_image(b"", "v1.0.0")

    def test_non_esp_image_refused(self):
        """A file that does not start with the ESP image magic is not a
        firmware.bin — wrapping it would ship garbage with a valid header."""
        with self.assertRaises(ManifestError):
            bz.build_ota_image(b"\x00not-an-image", "v1.0.0")

    def test_component_over_255_refused(self):
        with self.assertRaises(ManifestError):
            bz.build_ota_image(FAKE_FW, "v1.256.0")

    def test_describe_suffix_versions_refused(self):
        """Packages are built from tag-exact checkouts only (§2 guard) —
        a dev-suffixed version is refused, never sanitized."""
        with self.assertRaises(ManifestError):
            bz.build_ota_image(FAKE_FW, "v1.2.3-5-gabc123")


class TestCli(unittest.TestCase):
    def test_cli_writes_ota_and_reports_hashes(self):
        with tempfile.TemporaryDirectory() as d:
            bin_path = os.path.join(d, "firmware.bin")
            out_path = os.path.join(d, "alurix-lamp.ota")
            with open(bin_path, "wb") as f:
                f.write(FAKE_FW)
            proc = subprocess.run(
                [sys.executable, os.path.join(SCRIPTS, "build_zigbee_ota.py"),
                 "--bin", bin_path, "--version", "1.1.0", "--out", out_path],
                capture_output=True, text=True, check=True)
            summary = json.loads(proc.stdout)
            with open(out_path, "rb") as f:
                data = f.read()
            self.assertEqual(summary["size"], len(data))
            self.assertEqual(summary["fileVersion"], 0x00010100)  # §3.4's example
            self.assertEqual(summary["manufacturerCode"], 0xFA2C)
            self.assertEqual(summary["imageType"], 0x1010)
            self.assertEqual(summary["otaHeaderString"], "Alurix-Lamp-01 v1.1.0")
            self.assertEqual(data[0:4], b"\x1e\xf1\xee\x0b")

    def test_cli_bench_image_type(self):
        """BUG-314: --image-type bench stamps 0xB010 in the header and the
        summary; the default stays the product's 0x1010 (checked above)."""
        with tempfile.TemporaryDirectory() as d:
            bin_path = os.path.join(d, "firmware.bin")
            out_path = os.path.join(d, "upgrade.ota")
            with open(bin_path, "wb") as f:
                f.write(FAKE_FW)
            proc = subprocess.run(
                [sys.executable, os.path.join(SCRIPTS, "build_zigbee_ota.py"),
                 "--bin", bin_path, "--version", "9.0.0",
                 "--image-type", "bench", "--out", out_path],
                capture_output=True, text=True, check=True)
            summary = json.loads(proc.stdout)
            with open(out_path, "rb") as f:
                data = f.read()
            self.assertEqual(summary["imageType"], 0xB010)
            self.assertEqual(bz.parse_ota_header(data)["image_type"], 0xB010)
            self.assertEqual(struct.unpack_from("<H", data, 10)[0], 0xFA2C)

    def test_cli_refuses_non_ota_out(self):
        with tempfile.TemporaryDirectory() as d:
            bin_path = os.path.join(d, "firmware.bin")
            with open(bin_path, "wb") as f:
                f.write(FAKE_FW)
            proc = subprocess.run(
                [sys.executable, os.path.join(SCRIPTS, "build_zigbee_ota.py"),
                 "--bin", bin_path, "--version", "1.1.0",
                 "--out", os.path.join(d, "wrong.bin")],
                capture_output=True, text=True)
            self.assertNotEqual(proc.returncode, 0)

    def test_cli_custom_manufacturer_code(self):
        """ZB-22: --manufacturer-code accepts an int/0xHEX u16 so
        build_zigbee_ota_images.sh needs no embedded Python byte-splicing."""
        with tempfile.TemporaryDirectory() as d:
            bin_path = os.path.join(d, "firmware.bin")
            out_path = os.path.join(d, "foreign.ota")
            with open(bin_path, "wb") as f:
                f.write(FAKE_FW)
            proc = subprocess.run(
                [sys.executable, os.path.join(SCRIPTS, "build_zigbee_ota.py"),
                 "--bin", bin_path, "--version", "9.9.9",
                 "--manufacturer-code", "0xDEAD",
                 "--image-type", "bench",
                 "--out", out_path],
                capture_output=True, text=True, check=True)
            summary = json.loads(proc.stdout)
            with open(out_path, "rb") as f:
                data = f.read()
            parsed = bz.parse_ota_header(data)
            self.assertEqual(summary["manufacturerCode"], 0xDEAD)
            self.assertEqual(summary["imageType"], bz.ZIGBEE_IMAGE_TYPE_BENCH)
            self.assertEqual(parsed["manufacturer_code"], 0xDEAD)
            self.assertEqual(parsed["image_type"], bz.ZIGBEE_IMAGE_TYPE_BENCH)

    def test_cli_manufacturer_code_out_of_range_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            bin_path = os.path.join(d, "firmware.bin")
            with open(bin_path, "wb") as f:
                f.write(FAKE_FW)
            for bad in ("0x10000", "-1", "dead"):
                with self.subTest(code=bad):
                    proc = subprocess.run(
                        [sys.executable, os.path.join(SCRIPTS, "build_zigbee_ota.py"),
                         "--bin", bin_path, "--version", "9.9.9",
                         "--manufacturer-code", bad,
                         "--out", os.path.join(d, "x.ota")],
                        capture_output=True, text=True)
                    self.assertNotEqual(proc.returncode, 0)


class TestIdentityConsistency(unittest.TestCase):
    """BUG-153: zb_identity.h (device) and manifest_dialects.py (pipeline)
    carry the same permanent identity. Parse the C header — no compile."""

    @classmethod
    def setUpClass(cls):
        with open(os.path.join(ZB_SRC, "zb_identity.h")) as f:
            cls.header = f.read()

    def _c_define(self, name):
        m = re.search(rf"#define\s+{name}\s+(\S+)", self.header)
        self.assertIsNotNone(m, f"{name} missing from zb_identity.h")
        return m.group(1)

    def test_manufacturer_code_matches(self):
        self.assertEqual(int(self._c_define("ALURIX_ZB_MANUFACTURER_CODE"), 16),
                         md.ZIGBEE_MANUFACTURER_CODE)

    def test_image_type_matches(self):
        self.assertEqual(int(self._c_define("ALURIX_ZB_IMAGE_TYPE"), 16),
                         md.ZIGBEE_IMAGE_TYPE)

    def test_bench_image_type_matches_and_differs_from_production(self):
        """BUG-314: the bench-only type has one value on both sides, and it
        is not the product's."""
        self.assertEqual(int(self._c_define("ALURIX_ZB_IMAGE_TYPE_BENCH"), 16),
                         md.ZIGBEE_IMAGE_TYPE_BENCH)
        self.assertNotEqual(md.ZIGBEE_IMAGE_TYPE_BENCH, md.ZIGBEE_IMAGE_TYPE)

    def test_model_identifier_matches(self):
        m = re.search(r'#define\s+ALURIX_ZB_MODEL_IDENTIFIER\s+"([^"]+)"',
                      self.header)
        self.assertIsNotNone(m)
        self.assertEqual(m.group(1), md.ZIGBEE_MODEL_ID)

    def test_zcl_pascal_string_length_prefix_is_correct(self):
        """The ZCL form's length byte must equal strlen(model)."""
        m = re.search(r'#define\s+ALURIX_ZB_MODEL_IDENTIFIER_ZCL\s+"\\x([0-9A-Fa-f]{2})"\s+"([^"]+)"',
                      self.header)
        self.assertIsNotNone(m, "ZCL Pascal-string form missing/misshaped")
        self.assertEqual(int(m.group(1), 16), len(m.group(2)))
        self.assertEqual(m.group(2), md.ZIGBEE_MODEL_ID)

    def test_z2m_entry_accepts_builder_header_string(self):
        """The optional otaHeaderString flows from the builder's summary
        into the index entry."""
        entry = md.z2m_index_entry(
            version="1.1.0", base_url="https://ota.alurix.io",
            sha512="ab" * 64, file_size=1234,
            ota_header_string=bz.ota_header_string("1.1.0"))
        self.assertEqual(entry["otaHeaderString"], "Alurix-Lamp-01 v1.1.0")


if __name__ == "__main__":
    unittest.main()
