#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""
partition_size.py — resolve partition sizes from the canonical partition table.

`firmware/partitions_unified.csv` is the single source of truth for the flash
layout: it is the table esptool writes to 0x8000, so if any other file
disagrees with it, that file is wrong and the hardware is right.

Every size limit that is *enforced* should be derived through this module
rather than hardcoded, so that resizing a partition means editing one file.

Usage as a CLI:

    python3 firmware/scripts/partition_size.py ota_0            # -> 1310720
    python3 firmware/scripts/partition_size.py --firmware zigbee
    python3 firmware/scripts/partition_size.py --firmware custom-wifi --percent 90

Usage as a module:

    from partition_size import partition_size, firmware_limits

    max_bytes = partition_size("ota_0")
    max_bytes, warn_bytes = firmware_limits("custom-wifi")

Note on the build-only CSVs: `custom-wifi/partitions_pio_check.csv` and
`zigbee/partitions.csv` exist solely to steer PlatformIO's "first app
partition" heuristic. They are not size authorities and are deliberately not
read here — hardware always receives partitions_unified.csv.
"""

import argparse
import csv
import os
import sys
from dataclasses import dataclass

# The canonical flash address where esptool writes the ESP-IDF partition table.
PARTITION_TABLE_OFFSET = 0x8000

# Percentage of the hard limit at which builds emit a "getting close" warning.
# Deriving the warn threshold from the max (rather than hardcoding both) means
# the two can never invert — a bug that previously made custom-wifi's warning
# branch unreachable.
DEFAULT_WARN_PERCENT = 90

# Which partition each shipping firmware is flashed into. Firmwares absent from
# this map (pcb-test, effects-tuner) are local development tools that are never
# released and have no partition budget to enforce.
FIRMWARE_PARTITION = {
    "custom-wifi": "ota_0",
    "setup-portal": "factory",
    "esphome": "ota_0",
    "zigbee": "ota_1",
}

# firmware/scripts/partition_size.py -> firmware/partitions_unified.csv
DEFAULT_CSV = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), os.pardir, "partitions_unified.csv"
)


class PartitionError(Exception):
    """Raised when the partition table cannot be read or a lookup fails."""


@dataclass
class PartitionEntry:
    """One row from the canonical ESP-IDF partition table."""

    name: str
    type: str
    subtype: str
    offset: int
    size: int

    @property
    def offset_hex(self) -> str:
        return f"0x{self.offset:X}"

    @property
    def size_human(self) -> str:
        if self.size >= 1024 * 1024:
            return f"{self.size / (1024 * 1024):.2f} MB"
        return f"{self.size / 1024:.0f} KB"

    def __getitem__(self, key: str):
        return getattr(self, key)


def _parse_size(raw):
    """Parse an ESP-IDF partition size field into bytes.

    Accepts hex (0x140000), decimal (1310720), and the K/M suffixes that the
    ESP-IDF partition tool permits (1M, 256K). The unified table uses hex
    today; the suffixes are handled so a future edit in either style works.
    """
    text = raw.strip()
    if not text:
        raise PartitionError("empty size field")

    multiplier = 1
    if text[-1] in ("K", "k"):
        multiplier, text = 1024, text[:-1]
    elif text[-1] in ("M", "m"):
        multiplier, text = 1024 * 1024, text[:-1]

    try:
        return int(text, 0) * multiplier
    except ValueError as exc:
        raise PartitionError(f"could not parse size {raw!r}") from exc


def parse_table(csv_path=DEFAULT_CSV):
    """Return {name: PartitionEntry} for every row in the partition table.

    Single canonical CSV parser for both build scripts and device test tooling
    (SH-26): parses both offset and size via `_parse_size()` so hex, decimal,
    and K/M suffix forms work everywhere.
    """
    if not os.path.exists(csv_path):
        raise PartitionError(f"partition table not found: {csv_path}")

    entries = {}
    with open(csv_path, newline="", encoding="utf-8") as handle:
        for row in csv.reader(handle):
            if not row:
                continue
            name = row[0].strip()
            # Skip comments and the commented-out header row.
            if not name or name.startswith("#"):
                continue
            if len(row) < 5:
                raise PartitionError(f"malformed partition row: {row!r}")
            entries[name] = PartitionEntry(
                name=name,
                type=row[1].strip(),
                subtype=row[2].strip(),
                offset=_parse_size(row[3]),
                size=_parse_size(row[4]),
            )

    if not entries:
        raise PartitionError(f"no partitions parsed from {csv_path}")
    return entries


def load_partitions(csv_path=DEFAULT_CSV):
    """Return {name: size_in_bytes} for every row in the partition table."""
    return {name: entry.size for name, entry in parse_table(csv_path).items()}


def app_partitions(csv_path=DEFAULT_CSV):
    """Return the set of app-type partition names — the only valid flash slots.

    Used by the manifest generator (D5.2): a manifest entry's `slot` field is
    authoritative for where the portal writes, so every emitted slot must be a
    real app partition in the canonical table.
    """
    apps = {
        name
        for name, entry in parse_table(csv_path).items()
        if entry.type == "app"
    }
    if not apps:
        raise PartitionError(f"no app partitions parsed from {csv_path}")
    return apps


def partition_offsets(csv_path=DEFAULT_CSV):
    """Return {name: offset_in_bytes} for every row in the partition table.

    Mirrors app_partitions(): the composer (BUG-253) derives every flash
    offset it writes from the canonical table, never from a literal — the
    same rule §5 applies to sizes. The offset field is column 4 (index 3).
    """
    return {name: entry.offset for name, entry in parse_table(csv_path).items()}


def partition_size(name, csv_path=DEFAULT_CSV):
    """Return the size in bytes of the named partition."""
    partitions = load_partitions(csv_path)
    if name not in partitions:
        known = ", ".join(sorted(partitions))
        raise PartitionError(f"no partition named {name!r}. Known: {known}")
    return partitions[name]


def partition_for_firmware(firmware):
    """Return the partition name a shipping firmware is flashed into."""
    if firmware not in FIRMWARE_PARTITION:
        known = ", ".join(sorted(FIRMWARE_PARTITION))
        raise PartitionError(f"unknown firmware {firmware!r}. Known: {known}")
    return FIRMWARE_PARTITION[firmware]


def firmware_limits(firmware, warn_percent=DEFAULT_WARN_PERCENT, csv_path=DEFAULT_CSV):
    """Return (max_bytes, warn_bytes) for a shipping firmware."""
    max_bytes = partition_size(partition_for_firmware(firmware), csv_path)
    return max_bytes, max_bytes * warn_percent // 100


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Resolve partition sizes from partitions_unified.csv."
    )
    parser.add_argument("partition", nargs="?", help="partition name, e.g. ota_0")
    parser.add_argument(
        "--firmware", help="resolve via firmware name instead, e.g. custom-wifi"
    )
    parser.add_argument(
        "--percent",
        type=int,
        help="print this percentage of the size instead (for warn thresholds)",
    )
    parser.add_argument("--csv", default=DEFAULT_CSV, help="override the table path")
    parser.add_argument(
        "--list", action="store_true", help="print every partition and its size"
    )
    args = parser.parse_args(argv)

    try:
        if args.list:
            for name, size in load_partitions(args.csv).items():
                print(f"{name}\t{size}")
            return 0

        if args.firmware:
            size = partition_size(partition_for_firmware(args.firmware), args.csv)
        elif args.partition:
            size = partition_size(args.partition, args.csv)
        else:
            parser.error("give a partition name, --firmware, or --list")

        print(size * args.percent // 100 if args.percent else size)
        return 0
    except PartitionError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
