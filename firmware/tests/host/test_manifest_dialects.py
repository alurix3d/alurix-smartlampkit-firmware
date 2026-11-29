#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""
test_manifest_dialects.py — host tests for firmware/scripts/manifest_dialects.py

BUG-146: one release data source, every manifest dialect (ota-architecture.md
§3.2/§3.3/§3.4, D2.1/D2.3). These tests pin each dialect's EXACT field set
against its format authority:

- runtime: §3.2 (D2.3) — {name, version, url, sha256, size, summary,
  released_at}, url = <base>/<fw>/<X.Y.Z>/firmware.bin (the §4 versioned key
  layout, shared with generate_manifest.py through manifest_core.prod_key).

- esphome: the shipped parser in ESPHome 2026.4.4,
  components/http_request/update/http_request_update.cpp lines 136–168
  (HttpRequestUpdate::update_task). What it reads, quoted:
      L137  if (!root["name"].is<const char*>() ||
            !root["version"].is<const char*>() ||
            !root["builds"].is<JsonArray>()) { ... return false; }
      L147  if (!build["chipFamily"].is<const char*>()) ... return false;
      L151  if (build["chipFamily"] == ESPHOME_VARIANT) {
      L157    if (!ota["path"].is<const char*>() ||
              !ota["md5"].is<const char*>()) ... return false;
      L164    if (ota["summary"].is<const char*>()) ...   // optional
      L166    if (ota["release_url"].is<const char*>()) ... // optional
  L184–193: a path containing "http" is used verbatim (we emit absolute).
  L223: update offered on STRING inequality vs ESPHOME_PROJECT_VERSION —
  the manifest version must be the exact bare X.Y.Z the tag injects (D7.4).
  ESPHOME_VARIANT for ESP32-C6 is "ESP32-C6" (components/esp32/const.py:48,
  cg.add_define in components/esp32/__init__.py:1711).
  Integrity: TLS + MD5 only (D7.2) — md5 is required, sha256 is not read.

- z2m: the live Koenkk/zigbee-OTA index
  (https://raw.githubusercontent.com/Koenkk/zigbee-OTA/master/index.json,
  fetched 2026-08-25, 898 entries). Universal per-entry fields: fileName,
  fileVersion, fileSize, url, imageType, manufacturerCode, sha512,
  otaHeaderString; optional: modelId, manufacturerName, originalUrl,
  releaseNotes, hardwareVersionMin/Max, min/maxFileVersion. We emit the
  universal set minus otaHeaderString (it lives inside the .ota header —
  BUG-147's builder) plus modelId + manufacturerName; fileVersion is the
  D1.4 byte-packed semver.
"""

import hashlib
import importlib.util
import json
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SCRIPT = REPO / "firmware" / "scripts" / "manifest_dialects.py"

spec = importlib.util.spec_from_file_location("manifest_dialects", SCRIPT)
md = importlib.util.module_from_spec(spec)
spec.loader.exec_module(md)

SHA256 = "ab" * 32
MD5 = "cd" * 16
SHA512 = "ef" * 64
BASE = "https://ota.alurix.io"


class TestPackFileVersion(unittest.TestCase):
    """D1.4: vMM.mm.pp → 0x00MMmmpp, one byte per component."""

    def test_packing_examples(self):
        self.assertEqual(md.pack_file_version("v1.2.3"), 0x00010203)
        self.assertEqual(md.pack_file_version("v0.4.0"), 0x00000400)
        self.assertEqual(md.pack_file_version("1.2.3"), 0x00010203)  # bare ok
        self.assertEqual(md.pack_file_version("v1.1.0"), 0x00010100)  # §3.4's example
        self.assertEqual(md.pack_file_version("v255.255.255"), 0x00FFFFFF)
        self.assertEqual(md.pack_file_version("v0.0.0"), 0)

    def test_components_over_255_are_refused_not_truncated(self):
        for bad in ("v256.0.0", "v0.256.0", "v0.0.256", "v1.2.999"):
            with self.subTest(version=bad):
                with self.assertRaises(SystemExit):
                    md.pack_file_version(bad)

    def test_monotonic_across_versions(self):
        # The point of byte-packing: coordinators compare fileVersion
        # numerically, so semver order must survive the packing.
        self.assertLess(md.pack_file_version("v0.4.0"),
                        md.pack_file_version("v0.4.1"))
        self.assertLess(md.pack_file_version("v0.255.255"),
                        md.pack_file_version("v1.0.0"))

    def test_non_release_versions_are_refused(self):
        for bad in ("v1.2.3-dirty", "v1.2.3-4-gabc1234", "1.2", "", "abc"):
            with self.subTest(version=bad):
                with self.assertRaises(SystemExit):
                    md.pack_file_version(bad)


class TestRuntimeManifest(unittest.TestCase):
    """§3.2 / D2.3: the manifest custom-wifi polls."""

    def make(self, **kw):
        args = dict(firmware="custom-wifi", version="1.3.0", base_url=BASE,
                    sha256=SHA256, size=998244,
                    summary="Fixed color temperature drift at low brightness",
                    released_at="2026-09-01T17:00:00Z")
        args.update(kw)
        return md.runtime_manifest(**args)

    def test_exact_field_set_and_values(self):
        m = self.make()
        self.assertEqual(list(m.keys()), ["name", "version", "url", "sha256",
                                          "size", "summary", "released_at"])
        self.assertEqual(m["name"], "custom-wifi")
        self.assertEqual(m["version"], "1.3.0")
        self.assertEqual(m["sha256"], SHA256)
        self.assertEqual(m["size"], 998244)
        self.assertEqual(m["summary"],
                         "Fixed color temperature drift at low brightness")
        self.assertEqual(m["released_at"], "2026-09-01T17:00:00Z")

    def test_url_is_the_versioned_key_layout(self):
        # §4: <base>/<fw>/<X.Y.Z>/firmware.bin — same layout prod_key defines.
        m = self.make()
        self.assertEqual(
            m["url"], "https://ota.alurix.io/custom-wifi/1.3.0/firmware.bin")

    def test_version_normalized_to_bare_semver(self):
        # D1.2: manifests carry bare X.Y.Z, leading 'v' stripped on input.
        m = self.make(version="v1.3.0")
        self.assertEqual(m["version"], "1.3.0")
        self.assertIn("/1.3.0/", m["url"])

    def test_dirty_and_describe_versions_are_refused(self):
        for bad in ("1.3.0-dirty", "v1.3.0-2-gabc1234"):
            with self.subTest(version=bad):
                with self.assertRaises(SystemExit):
                    self.make(version=bad)

    def test_bad_sha256_is_refused(self):
        for bad in ("xyz", SHA256[:-2], SHA256 + "ab", ""):
            with self.subTest(sha256=bad):
                with self.assertRaises(SystemExit):
                    self.make(sha256=bad)

    def test_trailing_slash_on_base_url_does_not_double(self):
        m = self.make(base_url=BASE + "/")
        self.assertNotIn("//custom-wifi", m["url"].replace("https://", ""))


class TestEsphomeManifest(unittest.TestCase):
    """§3.3 / D7.1: exactly what ESPHome 2026.4.4's http_request update
    parser reads (http_request_update.cpp L136–168, quoted in the module
    docstring above)."""

    def make(self, **kw):
        args = dict(firmware="esphome", version="1.2.0", base_url=BASE,
                    md5=MD5)
        args.update(kw)
        return md.esphome_manifest(**args)

    def test_required_fields_the_parser_checks(self):
        m = self.make()
        # L137–138: name, version, builds are required at top level.
        self.assertEqual(list(m.keys()), ["name", "version", "builds"])
        self.assertIsInstance(m["builds"], list)
        build = m["builds"][0]
        # L147/L151: chipFamily must equal the device's ESPHOME_VARIANT.
        self.assertEqual(build["chipFamily"], "ESP32-C6")
        # L157: ota.path and ota.md5 are required on the matching build.
        self.assertEqual(
            build["ota"]["path"],
            "https://ota.alurix.io/esphome/1.2.0/firmware.bin")
        self.assertEqual(build["ota"]["md5"], MD5)

    def test_minimal_manifest_has_no_optional_fields(self):
        build = self.make()["builds"][0]
        self.assertEqual(list(build["ota"].keys()), ["path", "md5"])

    def test_optional_summary_and_release_url_when_provided(self):
        # L164–167: summary and release_url are the only optional ota fields
        # the parser reads.
        build = self.make(summary="Thermal fix",
                          release_url="https://alurix.io/rel/1.2.0")["builds"][0]
        self.assertEqual(list(build["ota"].keys()),
                         ["path", "md5", "summary", "release_url"])
        self.assertEqual(build["ota"]["summary"], "Thermal fix")
        self.assertEqual(build["ota"]["release_url"],
                         "https://alurix.io/rel/1.2.0")

    def test_path_is_absolute(self):
        # L184: a path containing "http" is used verbatim — absolute URLs
        # survive the manifest being mirrored.
        self.assertTrue(self.make()["builds"][0]["ota"]["path"]
                        .startswith("https://"))

    def test_version_is_bare_string_for_string_equality_compare(self):
        # L223: the updater compares version strings for EQUALITY — a "v"
        # prefix or describe suffix would make every device see an update
        # forever (or never).
        self.assertEqual(self.make(version="v1.2.0")["version"], "1.2.0")
        with self.assertRaises(SystemExit):
            self.make(version="1.2.0-dirty")

    def test_md5_is_required_and_validated(self):
        # D7.2: this channel's integrity is TLS + MD5.
        for bad in ("", "zz" * 16, MD5[:-2], SHA256):
            with self.subTest(md5=bad):
                with self.assertRaises(SystemExit):
                    self.make(md5=bad)


class TestZ2mIndexEntry(unittest.TestCase):
    """§3.4 rung 1 / D8.4: the Koenkk/zigbee-OTA index-entry shape (live
    index fetched 2026-08-25 — field census in the module docstring)."""

    def make(self, **kw):
        args = dict(version="1.1.0", base_url=BASE, sha512=SHA512,
                    file_size=160242)
        args.update(kw)
        return md.z2m_index_entry(**args)

    def test_exact_field_set(self):
        e = self.make()
        self.assertEqual(list(e.keys()),
                         ["fileName", "fileVersion", "fileSize", "url",
                          "imageType", "manufacturerCode", "sha512",
                          "modelId", "manufacturerName"])

    def test_image_identity_matches_section_3_4(self):
        e = self.make()
        self.assertEqual(e["manufacturerCode"], 0xFA2C)   # 64044
        self.assertEqual(e["manufacturerCode"], 64044)
        self.assertEqual(e["imageType"], 0x1010)          # 4112
        self.assertEqual(e["imageType"], 4112)
        self.assertEqual(e["modelId"], "Alurix-Lamp-01")
        self.assertEqual(e["manufacturerName"], ["Alurix"])

    def test_file_version_is_byte_packed_semver(self):
        # D1.4 and §3.4's own example: v1.1.0 → 0x00010100.
        self.assertEqual(self.make()["fileVersion"], 0x00010100)
        self.assertEqual(self.make(version="v0.4.0")["fileVersion"], 0x00000400)

    def test_current_version_window_is_off_for_production(self):
        """BUG-309: minFileVersion/maxFileVersion exist for the bench
        fixture only. A production entry (no window argument) is
        byte-identical to before — a customer on ANY older release must be
        offered the update — and the CLI has no way to set one."""
        e = self.make()
        self.assertNotIn("minFileVersion", e)
        self.assertNotIn("maxFileVersion", e)
        self.assertEqual(self.make(current_version_window=None), e)
        import contextlib
        import io
        with contextlib.redirect_stderr(io.StringIO()):
            with self.assertRaises(SystemExit):
                md.main(["z2m", "--version", "1.1.0", "--base-url", BASE,
                         "--sha512", SHA512, "--size", "1",
                         "--current-version-window", "1:1"])

    def test_current_version_window_emits_zigpy_z2m_keys(self):
        """The keys are the ones zigpy's z2m provider reads
        (zigpy 2.1.0 providers.py BaseZ2MProvider._load_z2m_index:
        minFileVersion → min_current_file_version, maxFileVersion →
        max_current_file_version; both integers in its JSON schema)."""
        e = self.make(current_version_window=(0x100, 0x100))
        self.assertEqual(md.Z2M_MIN_CURRENT_VERSION_KEY, "minFileVersion")
        self.assertEqual(md.Z2M_MAX_CURRENT_VERSION_KEY, "maxFileVersion")
        self.assertEqual(e["minFileVersion"], 0x100)
        self.assertEqual(e["maxFileVersion"], 0x100)
        self.assertIsInstance(e["minFileVersion"], int)
        # Appended after the production field set — the production prefix
        # is unchanged.
        self.assertEqual(list(e.keys())[:-2], list(self.make().keys()))
        self.assertEqual(list(e.keys())[-2:],
                         ["minFileVersion", "maxFileVersion"])
        for bad in ((0x200, 0x100), (-1, 1), ("x", 1), (1,)):
            with self.subTest(window=bad):
                with self.assertRaises(SystemExit):
                    self.make(current_version_window=bad)

    def test_url_and_filename(self):
        e = self.make()
        self.assertEqual(e["fileName"], "alurix-lamp.ota")
        self.assertEqual(
            e["url"], "https://ota.alurix.io/zigbee/1.1.0/alurix-lamp.ota")
        self.assertEqual(e["fileSize"], 160242)
        self.assertEqual(e["sha512"], SHA512)

    def test_custom_ota_filename_flows_into_url(self):
        e = self.make(file_name="alurix-lamp-v2.ota")
        self.assertEqual(e["fileName"], "alurix-lamp-v2.ota")
        self.assertTrue(e["url"].endswith("/zigbee/1.1.0/alurix-lamp-v2.ota"))

    def test_non_ota_filename_is_refused(self):
        # §4.5: the index entries describe .ota PACKAGES, never the bare bin.
        with self.assertRaises(SystemExit):
            self.make(file_name="firmware.bin")

    def test_bad_sha512_is_refused(self):
        for bad in (SHA256, "", SHA512[:-2]):
            with self.subTest(sha512=bad):
                with self.assertRaises(SystemExit):
                    self.make(sha512=bad)


class TestHashHelpers(unittest.TestCase):
    """md5 (D7.2) and sha512 (Z2M) computed alongside the sha256 the rest of
    the pipeline uses."""

    def test_md5_and_sha512_correctness(self):
        import tempfile
        payload = b"alurix-test-payload" * 1000
        with tempfile.NamedTemporaryFile() as f:
            f.write(payload)
            f.flush()
            p = Path(f.name)
            self.assertEqual(md.md5_file(p), hashlib.md5(payload).hexdigest())
            self.assertEqual(md.sha512_file(p),
                             hashlib.sha512(payload).hexdigest())
            self.assertEqual(md.sha256_file(p),
                             hashlib.sha256(payload).hexdigest())


class TestSharedCoreWithAggregate(unittest.TestCase):
    """BUG-146's refactor contract: the dialects and generate_manifest.py
    share one entry-construction core (manifest_core.py), so the layouts
    cannot drift. test_generate_manifest.py pins the other half."""

    def test_runtime_url_equals_prod_key_layout(self):
        from manifest_core import prod_key
        m = md.runtime_manifest("custom-wifi", "1.3.0", BASE, SHA256, 1)
        self.assertEqual(m["url"], f"{BASE}/{prod_key('custom-wifi', '1.3.0')}")

    def test_aggregate_entry_is_reexported_and_portal_shaped(self):
        # §3.1: the portal contract's {name, version, slot, url, sha256,
        # size} — order included (serialized manifests are byte-compared).
        e = md.aggregate_entry("custom-wifi", "1.3.0",
                               f"{BASE}/custom-wifi/1.3.0/firmware.bin",
                               SHA256, 998244)
        self.assertEqual(list(e.keys()),
                         ["name", "version", "slot", "url", "sha256", "size"])
        self.assertEqual(e["slot"], "ota_0")


class TestCli(unittest.TestCase):
    """The CLI prints exactly the pure function's JSON."""

    def test_cli_runtime_roundtrip(self):
        import contextlib
        import io
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            md.main(["runtime", "--firmware", "custom-wifi",
                     "--version", "1.3.0", "--base-url", BASE,
                     "--sha256", SHA256, "--size", "998244",
                     "--summary", "s", "--released-at", "2026-09-01T17:00:00Z"])
        self.assertEqual(json.loads(buf.getvalue()),
                         md.runtime_manifest("custom-wifi", "1.3.0", BASE,
                                             SHA256, 998244, "s",
                                             "2026-09-01T17:00:00Z"))

    def test_cli_z2m_computes_from_local_ota_file(self):
        import contextlib
        import io
        import tempfile
        payload = b"\x1e\xf1\xee\x0b" + b"z" * 100  # content irrelevant here
        with tempfile.NamedTemporaryFile(suffix=".ota") as f:
            f.write(payload)
            f.flush()
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                md.main(["z2m", "--version", "1.1.0", "--base-url", BASE,
                         "--ota-path", f.name])
            e = json.loads(buf.getvalue())
            self.assertEqual(e["fileSize"], len(payload))
            self.assertEqual(e["sha512"],
                             hashlib.sha512(payload).hexdigest())
            self.assertEqual(e["fileName"], Path(f.name).name)

    def test_cli_esphome_requires_md5_or_bin(self):
        with self.assertRaises(SystemExit):
            md.main(["esphome", "--firmware", "esphome", "--version", "1.2.0",
                     "--base-url", BASE])


if __name__ == "__main__":
    unittest.main(verbosity=2)
