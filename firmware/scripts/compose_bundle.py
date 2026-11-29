#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Alurix Smart Lamp Kit — deterministic flash-bundle composer (BUG-253)

Implements the §4.5 "bundle" artifact (docs/ota-architecture.md): a flashable
composition of bootloader + partition table + specific firmware image
versions, merged into one file flashed at 0x0. One file, one hash, tested
once — consumed identically by the flash tool's options, deploy_factory.py
--image, and the factory.

Recipes are DATA (the RECIPES table below), never code paths. Current set:

  factory             portal@factory + esphome@ota_0 + zigbee@ota_1
  portal-esphome      portal@factory + esphome@ota_0
  portal-custom-wifi  portal@factory + custom-wifi@ota_0
  portal-zigbee       portal@factory + zigbee@ota_1

Every one-app recipe leaves the OTHER app slot and the nvs + otadata regions
0xFF (erased) — the flash tool's one-app-per-image decision (§8) — and every
image is padded through the END of ota_1. That padding is a regression
guard, not waste: an un-padded image leaves a used board's stale firmware
alive in the unused slot (observed live on bench board 3E38; see
web/flash-tool/tools/make_merged.sh, the ad-hoc composer this replaces).
Do not optimize it away.

Offsets are NEVER hardcoded: every partition offset and size is resolved
from firmware/partitions_unified.csv via partition_size.py. The only two
literals are the ESP32-C6 bootloader offset (0x0) and ESP-IDF's partition
table offset (0x8000) — structural constants of the chip/IDF that the CSV
cannot describe (the table cannot list its own location); both are sanity
checked against the CSV's first partition.

DETERMINISM: identical inputs produce a byte-identical image. Assembly is
direct byte layout (no esptool merge_bin), no timestamps enter the image;
only the sidecar manifest carries composed_at. Bundle identity is the plain
build id passed in (e.g. standard-2026-09-01.1, or a dev git-describe) —
bundles are selected, not upgraded, so no semver.

Usage:
    python3 compose_bundle.py <recipe> --parts-dir DIR --build-id ID \
        --out-dir DIR [--version V] [--csv PATH]
    python3 compose_bundle.py --list-recipes

The parts directory must hold: bootloader.bin, partitions.bin, and the app
binaries a recipe names (portal.bin, esphome.bin, custom-wifi.bin,
zigbee.bin). Output: <recipe>-<build-id>.bin plus <recipe>-<build-id>.json
(the member manifest: per-part version/sha256/size/offset + bundle_sha256).
"""

import argparse
import hashlib
import json
import sys
from datetime import datetime, timezone
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from partition_size import (  # noqa: E402
    DEFAULT_CSV, PartitionError, app_partitions, load_partitions,
    partition_offsets,
)

# --- Structural chip/IDF constants — deliberately NOT in the CSV ----------
# The bootloader lives at 0x0 on ESP32-C6 and the partition table at ESP-IDF's
# CONFIG_PARTITION_TABLE_OFFSET default, 0x8000. Neither is a partition, so the
# canonical table cannot carry them; compose() asserts they are consistent
# with the CSV (first partition must start at or after the table's end).
BOOTLOADER_OFFSET = 0x0
PARTITION_TABLE_OFFSET = 0x8000
PARTITION_TABLE_MAX = 0x1000  # 4 KB: table + md5 digest

ERASED_BYTE = 0xFF

# --- Recipes: data, not code ----------------------------------------------
# recipe -> {app partition slot: part name}. bootloader.bin + partitions.bin
# are implicit members of every recipe. Anything not written stays 0xFF, and
# every image extends through the end of ota_1 (see module docstring).
RECIPES = {
    "factory": {
        "factory": "portal",
        "ota_0": "esphome",
        "ota_1": "zigbee",
    },
    "portal-esphome": {
        "factory": "portal",
        "ota_0": "esphome",
    },
    "portal-custom-wifi": {
        "factory": "portal",
        "ota_0": "custom-wifi",
    },
    "portal-zigbee": {
        "factory": "portal",
        "ota_1": "zigbee",
    },
}

# Data regions that MUST read erased in every bundle so a flashed device
# cold-boots into the setup portal with no stale boot selection or config
# (§8: "NVS and otadata land erased too").
ERASED_DATA_REGIONS = ("nvs", "otadata")


class ComposeError(Exception):
    """Raised when a bundle cannot be composed correctly."""


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def image_length(csv_path=DEFAULT_CSV) -> int:
    """End of ota_1 — every bundle is padded through this byte (§8)."""
    offsets = partition_offsets(csv_path)
    sizes = load_partitions(csv_path)
    if "ota_1" not in offsets:
        raise ComposeError("partition table has no ota_1 — cannot pad image")
    return offsets["ota_1"] + sizes["ota_1"]


def erased_regions(recipe: str, csv_path=DEFAULT_CSV):
    """[(name, offset, size)] that must be 0xFF in this recipe's image.

    The unused app slot(s) plus nvs + otadata. Used both to self-check the
    composed image and by the host tests as the contract.
    """
    if recipe not in RECIPES:
        raise ComposeError(f"unknown recipe {recipe!r}")
    offsets = partition_offsets(csv_path)
    sizes = load_partitions(csv_path)
    used_slots = set(RECIPES[recipe])
    regions = []
    for name in ERASED_DATA_REGIONS:
        if name in offsets:
            regions.append((name, offsets[name], sizes[name]))
    for slot in sorted(app_partitions(csv_path)):
        if slot not in used_slots:
            regions.append((slot, offsets[slot], sizes[slot]))
    return regions


def _place(image: bytearray, offset: int, data: bytes, what: str, limit: int):
    if len(data) > limit:
        raise ComposeError(
            f"{what} is {len(data)} bytes — exceeds its {limit}-byte region")
    image[offset:offset + len(data)] = data


def compose(recipe: str, parts_dir: Path, build_id: str,
            version: str = None, csv_path=DEFAULT_CSV):
    """Compose one recipe. Returns (image_bytes, manifest_dict).

    Pure function of the input files + build id (composed_at aside): the
    image is deterministic, and the determinism host test holds this to
    byte-identity.
    """
    if recipe not in RECIPES:
        known = ", ".join(sorted(RECIPES))
        raise ComposeError(f"unknown recipe {recipe!r}. Known: {known}")

    offsets = partition_offsets(csv_path)
    sizes = load_partitions(csv_path)
    apps = app_partitions(csv_path)

    for slot in RECIPES[recipe]:
        if slot not in apps:
            raise ComposeError(
                f"recipe {recipe!r} names slot {slot!r}, which is not an app "
                f"partition in {csv_path}")

    first_partition = min(offsets.values())
    if first_partition < PARTITION_TABLE_OFFSET + PARTITION_TABLE_MAX:
        raise ComposeError(
            f"first partition at {first_partition:#x} overlaps the partition "
            f"table region at {PARTITION_TABLE_OFFSET:#x} — table offset "
            "constant and CSV disagree")

    total = image_length(csv_path)
    image = bytearray([ERASED_BYTE]) * total

    parts = {}

    def add_part(name: str, filename: str, offset: int, limit: int):
        path = parts_dir / filename
        if not path.is_file():
            raise ComposeError(f"missing part {filename!r} in {parts_dir}")
        data = path.read_bytes()
        if not data:
            raise ComposeError(f"part {filename!r} is empty")
        _place(image, offset, data, filename, limit)
        parts[name] = {
            "version": version or build_id,
            "sha256": sha256_bytes(data),
            "size": len(data),
            "offset": offset,
        }

    add_part("bootloader", "bootloader.bin", BOOTLOADER_OFFSET,
             PARTITION_TABLE_OFFSET - BOOTLOADER_OFFSET)
    add_part("partition-table", "partitions.bin", PARTITION_TABLE_OFFSET,
             min(PARTITION_TABLE_MAX, first_partition - PARTITION_TABLE_OFFSET))
    for slot, part_name in sorted(RECIPES[recipe].items()):
        add_part(part_name, f"{part_name}.bin", offsets[slot], sizes[slot])

    # Self-check the §8 invariant before anything leaves this function: the
    # unused slot(s) and nvs/otadata must read erased. By construction they
    # are — this guards against a future edit that breaks the construction.
    for name, offset, size in erased_regions(recipe, csv_path):
        region = image[offset:offset + size]
        if any(b != ERASED_BYTE for b in region):
            raise ComposeError(
                f"region {name!r} is not fully erased in recipe {recipe!r} — "
                "composition invariant broken")

    image = bytes(image)
    manifest = {
        "recipe": recipe,
        "build_id": build_id,
        "composed_at": datetime.now(timezone.utc).isoformat(),
        "parts": parts,
        "bundle_sha256": sha256_bytes(image),
    }
    return image, manifest


def compose_to_dir(recipe: str, parts_dir: Path, build_id: str, out_dir: Path,
                   version: str = None, csv_path=DEFAULT_CSV):
    """Compose and write <recipe>-<build_id>.bin + .json. Returns the paths."""
    image, manifest = compose(recipe, parts_dir, build_id,
                              version=version, csv_path=csv_path)
    out_dir.mkdir(parents=True, exist_ok=True)
    bin_path = out_dir / f"{recipe}-{build_id}.bin"
    json_path = out_dir / f"{recipe}-{build_id}.json"
    bin_path.write_bytes(image)
    json_path.write_text(json.dumps(manifest, indent=2) + "\n")
    return bin_path, json_path


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Compose a deterministic flash bundle (BUG-253).")
    parser.add_argument("recipe", nargs="?", help="recipe name, e.g. factory")
    parser.add_argument("--parts-dir", type=Path,
                        help="directory holding bootloader.bin, partitions.bin "
                             "and the app .bins")
    parser.add_argument("--build-id", help="bundle identity, e.g. "
                                           "standard-2026-09-01.1")
    parser.add_argument("--out-dir", type=Path, default=Path("."),
                        help="where to write the bundle + manifest")
    parser.add_argument("--version", help="member version recorded for every "
                                          "part (default: the build id)")
    parser.add_argument("--csv", default=DEFAULT_CSV,
                        help="override the partition table path")
    parser.add_argument("--list-recipes", action="store_true")
    args = parser.parse_args(argv)

    if args.list_recipes:
        for name, slots in RECIPES.items():
            members = ", ".join(f"{part}@{slot}"
                                for slot, part in sorted(slots.items()))
            print(f"{name}: {members}")
        return 0

    if not (args.recipe and args.parts_dir and args.build_id):
        parser.error("recipe, --parts-dir and --build-id are required "
                     "(or use --list-recipes)")

    try:
        bin_path, json_path = compose_to_dir(
            args.recipe, args.parts_dir, args.build_id, args.out_dir,
            version=args.version, csv_path=args.csv)
    except (ComposeError, PartitionError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1

    manifest = json.loads(json_path.read_text())
    print(f"✅ {bin_path.name}  {bin_path.stat().st_size} bytes  "
          f"sha256 {manifest['bundle_sha256'][:16]}…")
    print(f"   manifest: {json_path.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
