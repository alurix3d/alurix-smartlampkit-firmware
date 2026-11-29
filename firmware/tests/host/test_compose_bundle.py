#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""
test_compose_bundle.py — host tests for firmware/scripts/compose_bundle.py

BUG-253: the deterministic bundle composer (ota-architecture.md §4.5/§8).
The invariants held here are the ones that caused real field/bench bugs:
offsets derived from the canonical CSV (never literals), the image padded
0xFF through the end of ota_1 (stale-firmware-in-the-unused-slot, board
3E38), nvs+otadata erased, and byte-identical output for identical inputs.

All parts are tiny fakes; the REAL partitions_unified.csv is used so the
derived offsets are the ones hardware sees.
"""

import importlib.util
import json
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
SCRIPTS = REPO / "firmware" / "scripts"


def load(name):
    spec = importlib.util.spec_from_file_location(name, SCRIPTS / f"{name}.py")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


cb = load("compose_bundle")
ps = load("partition_size")

CSV = REPO / "firmware" / "partitions_unified.csv"

# Distinct, small fake parts — recognizable first bytes so placement is
# checkable byte-for-byte.
PARTS = {
    "bootloader.bin": b"BOOT" + bytes(60),
    "partitions.bin": b"PTAB" + bytes(28),
    "portal.bin": b"PORT" + bytes(100),
    "esphome.bin": b"ESPH" + bytes(200),
    "custom-wifi.bin": b"CWIF" + bytes(150),
    "zigbee.bin": b"ZGBE" + bytes(120),
}


def make_parts_dir(tmp):
    parts = Path(tmp) / "parts"
    parts.mkdir()
    for name, data in PARTS.items():
        (parts / name).write_bytes(data)
    return parts


class TestOffsetDerivation(unittest.TestCase):
    """Every offset in the image comes from the canonical CSV."""

    def test_offsets_accessor_matches_csv(self):
        offsets = ps.partition_offsets(CSV)
        # Spot-check against the table esptool actually writes to 0x8000.
        self.assertEqual(offsets["factory"], 0x10000)
        self.assertEqual(offsets["ota_0"], 0x110000)
        self.assertEqual(offsets["ota_1"], 0x250000)
        self.assertEqual(offsets["nvs"], 0x9000)
        self.assertEqual(offsets["otadata"], 0xD000)

    def test_parts_land_at_derived_offsets(self):
        offsets = ps.partition_offsets(CSV)
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            image, manifest = cb.compose("factory", parts, "b1")
        self.assertEqual(image[0:4], b"BOOT")
        self.assertEqual(image[cb.PARTITION_TABLE_OFFSET:
                               cb.PARTITION_TABLE_OFFSET + 4], b"PTAB")
        self.assertEqual(image[offsets["factory"]:offsets["factory"] + 4],
                         b"PORT")
        self.assertEqual(image[offsets["ota_0"]:offsets["ota_0"] + 4],
                         b"ESPH")
        self.assertEqual(image[offsets["ota_1"]:offsets["ota_1"] + 4],
                         b"ZGBE")
        for name, meta in manifest["parts"].items():
            if name in ("bootloader", "partition-table"):
                continue
            slot = [s for s, p in cb.RECIPES["factory"].items()
                    if p == name][0]
            self.assertEqual(meta["offset"], offsets[slot])

    def test_image_ends_exactly_at_end_of_ota_1(self):
        sizes = ps.load_partitions(CSV)
        offsets = ps.partition_offsets(CSV)
        expected = offsets["ota_1"] + sizes["ota_1"]
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            for recipe in cb.RECIPES:
                image, _ = cb.compose(recipe, parts, "b1")
                self.assertEqual(len(image), expected,
                                 f"{recipe} image not padded through ota_1")


class TestErasedRegions(unittest.TestCase):
    """§8: one app per image — the other slot and nvs+otadata read erased.

    The through-end-of-ota_1 padding is a regression guard (stale firmware
    survived an un-padded image on bench board 3E38). Do not weaken these.
    """

    def _region(self, image, name):
        off = ps.partition_offsets(CSV)[name]
        size = ps.load_partitions(CSV)[name]
        return image[off:off + size]

    def test_one_app_recipes_erase_other_slot_nvs_otadata(self):
        cases = {"portal-esphome": "ota_1",
                 "portal-custom-wifi": "ota_1",
                 "portal-zigbee": "ota_0"}
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            for recipe, unused_slot in cases.items():
                image, _ = cb.compose(recipe, parts, "b1")
                for region in (unused_slot, "nvs", "otadata"):
                    data = self._region(image, region)
                    self.assertTrue(all(b == 0xFF for b in data),
                                    f"{recipe}: {region} not fully 0xFF")

    def test_factory_recipe_erases_nvs_and_otadata(self):
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            image, _ = cb.compose("factory", parts, "b1")
        for region in ("nvs", "otadata"):
            self.assertTrue(all(b == 0xFF for b in self._region(image, region)))

    def test_erased_regions_contract(self):
        names = {name for name, _, _ in cb.erased_regions("portal-zigbee", CSV)}
        self.assertEqual(names, {"nvs", "otadata", "ota_0"})


class TestDeterminism(unittest.TestCase):
    def test_identical_inputs_are_byte_identical(self):
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            image1, m1 = cb.compose("portal-esphome", parts, "b1")
            image2, m2 = cb.compose("portal-esphome", parts, "b1")
        self.assertEqual(image1, image2)
        self.assertEqual(m1["bundle_sha256"], m2["bundle_sha256"])
        # Everything except the compose timestamp is identical too.
        m1.pop("composed_at"), m2.pop("composed_at")
        self.assertEqual(m1, m2)

    def test_compose_to_dir_files_are_byte_identical(self):
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            out1, out2 = Path(tmp) / "o1", Path(tmp) / "o2"
            bin1, _ = cb.compose_to_dir("factory", parts, "b1", out1)
            bin2, _ = cb.compose_to_dir("factory", parts, "b1", out2)
            self.assertEqual(bin1.read_bytes(), bin2.read_bytes())


class TestManifest(unittest.TestCase):
    def test_member_shas_and_sizes(self):
        import hashlib
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            image, manifest = cb.compose("portal-zigbee", parts, "std-1",
                                         version="v9.9.9")
        self.assertEqual(manifest["recipe"], "portal-zigbee")
        self.assertEqual(manifest["build_id"], "std-1")
        self.assertEqual(set(manifest["parts"]),
                         {"bootloader", "partition-table", "portal", "zigbee"})
        for name, filename in (("bootloader", "bootloader.bin"),
                               ("portal", "portal.bin"),
                               ("zigbee", "zigbee.bin")):
            data = PARTS[filename]
            self.assertEqual(manifest["parts"][name]["sha256"],
                             hashlib.sha256(data).hexdigest())
            self.assertEqual(manifest["parts"][name]["size"], len(data))
            self.assertEqual(manifest["parts"][name]["version"], "v9.9.9")
        self.assertEqual(manifest["bundle_sha256"],
                         hashlib.sha256(image).hexdigest())

    def test_version_defaults_to_build_id(self):
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            _, manifest = cb.compose("portal-esphome", parts, "v0.4.0-1-gaaa")
        for meta in manifest["parts"].values():
            self.assertEqual(meta["version"], "v0.4.0-1-gaaa")

    def test_output_filenames_carry_recipe_and_build_id(self):
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            bin_path, json_path = cb.compose_to_dir(
                "portal-esphome", parts, "standard-2026-09-01.1", Path(tmp))
            self.assertEqual(bin_path.name,
                             "portal-esphome-standard-2026-09-01.1.bin")
            self.assertEqual(json_path.name,
                             "portal-esphome-standard-2026-09-01.1.json")
            json.loads(json_path.read_text())  # valid JSON


class TestRefusals(unittest.TestCase):
    def test_unknown_recipe_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            with self.assertRaises(cb.ComposeError):
                cb.compose("standard", parts, "b1")

    def test_missing_part_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            (parts / "zigbee.bin").unlink()
            with self.assertRaises(cb.ComposeError):
                cb.compose("factory", parts, "b1")

    def test_oversized_app_refused(self):
        sizes = ps.load_partitions(CSV)
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            (parts / "portal.bin").write_bytes(
                bytes(sizes["factory"] + 1))
            with self.assertRaises(cb.ComposeError):
                cb.compose("portal-esphome", parts, "b1")

    def test_oversized_bootloader_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            (parts / "bootloader.bin").write_bytes(
                bytes(cb.PARTITION_TABLE_OFFSET + 1))
            with self.assertRaises(cb.ComposeError):
                cb.compose("portal-esphome", parts, "b1")

    def test_cli_unknown_recipe_exits_nonzero(self):
        with tempfile.TemporaryDirectory() as tmp:
            parts = make_parts_dir(tmp)
            rc = cb.main(["nonsense", "--parts-dir", str(parts),
                          "--build-id", "b1", "--out-dir", tmp])
            self.assertNotEqual(rc, 0)


class TestRecipeTable(unittest.TestCase):
    """Recipes are data; the §4.5 set must be present and slot-valid."""

    def test_recipe_set(self):
        self.assertEqual(set(cb.RECIPES),
                         {"factory", "portal-esphome",
                          "portal-custom-wifi", "portal-zigbee"})
        self.assertEqual(cb.RECIPES["factory"],
                         {"factory": "portal", "ota_0": "esphome",
                          "ota_1": "zigbee"})

    def test_all_recipe_slots_are_app_partitions(self):
        apps = ps.app_partitions(CSV)
        for recipe, slots in cb.RECIPES.items():
            for slot in slots:
                self.assertIn(slot, apps, f"{recipe}: {slot}")


if __name__ == "__main__":
    unittest.main()
