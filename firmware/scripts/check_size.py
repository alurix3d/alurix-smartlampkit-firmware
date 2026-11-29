# SPDX-License-Identifier: GPL-3.0-only
"""
check_size.py — PlatformIO post-build extra script (shared by all firmwares)

Runs after every successful build and checks the binary against the partition
it will actually be flashed into. This is the LOCAL enforcement layer — it
catches an oversized binary the moment you compile, before you push or flash.

Both thresholds are derived from `firmware/partitions_unified.csv` via
partition_size.py. Nothing here is hardcoded, so resizing a partition means
editing one file:

  - FAIL at 100% of the partition size — the binary cannot fit
  - WARN at 90% of it (DEFAULT_WARN_PERCENT) — you are getting close

Because WARN is computed as a percentage of MAX, the two can never invert.
They previously did in custom-wifi (warn 1363149 > fail 1310720), which made
the warning branch unreachable and silently removed all early warning.

Registered from each firmware's platformio.ini as:

    extra_scripts =
        post:../scripts/check_size.py

The firmware is identified from the PlatformIO project directory name, so the
same file serves custom-wifi, setup-portal and zigbee without configuration.
"""

import os
import sys

Import("env")  # noqa: F821 — PlatformIO injects this

# PlatformIO exec()s extra scripts through SCons, so __file__ is not defined
# here. Locate our own directory from the project instead: this file lives at
# firmware/scripts/ and every firmware at firmware/<name>/ — the same
# relationship the `post:../scripts/check_size.py` reference already assumes.
sys.path.insert(
    0, os.path.join(env["PROJECT_DIR"], os.pardir, "scripts")  # noqa: F821
)

from partition_size import (  # noqa: E402
    DEFAULT_WARN_PERCENT,
    PartitionError,
    firmware_limits,
    partition_for_firmware,
)

BAR = "=" * 60


def _configured_upload_max(env):
    """Return the upload.maximum_size PlatformIO checked the build against, or None.

    platformio.ini no longer declares one (SP-02). By the time this runs,
    espressif32's checkprogsize has set it from the first factory/ota_0 app in
    board_build.partitions (setup-portal, custom-wifi's build-only CSV), or
    left set_version.py's value from partitions_unified.csv (zigbee, whose
    build CSV has only ota_1). Reading it back makes a build-only CSV whose
    slot size drifted from the canonical table fail the build loudly.

    Any failure to read it degrades to None (a printed note, not a broken
    build) — this cross-check is a safety net, not the enforcement itself.
    """
    try:
        value = env.BoardConfig().get("upload.maximum_size", None)
        return int(value) if value else None
    except Exception:  # noqa: BLE001 — never let the guard break a build
        return None


def check_firmware_size(source, target, env):
    """Post-build action: check the firmware binary against its partition."""
    firmware_path = str(target[0])

    if not os.path.exists(firmware_path):
        print(f"[check_size] WARNING: binary not found at {firmware_path}")
        return

    firmware = os.path.basename(env["PROJECT_DIR"])

    try:
        partition = partition_for_firmware(firmware)
        max_bytes, warn_bytes = firmware_limits(firmware)
    except PartitionError as exc:
        # An unmapped firmware is a local dev tool with no partition budget
        # (pcb-test, effects-tuner). Say so and let the build pass.
        print(f"[check_size] skipped: {exc}")
        return

    size = os.path.getsize(firmware_path)
    pct = size * 100 // max_bytes
    size_kb = size / 1024
    max_kb = max_bytes / 1024

    configured = _configured_upload_max(env)
    if configured is not None and configured != max_bytes:
        pio_label = "PlatformIO upload.maximum_size"
        csv_label = f"partitions_unified.csv '{partition}'"
        width = max(len(pio_label), len(csv_label))
        print(
            f"\n{BAR}\n"
            f"  ❌ PARTITION LIMIT MISMATCH\n"
            f"  {pio_label:<{width}} = {configured}\n"
            f"  {csv_label:<{width}} = {max_bytes}\n"
            f"\n"
            f"  partitions_unified.csv is canonical — it is the table\n"
            f"  esptool writes to 0x8000. Make the app slot in this\n"
            f"  firmware's board_build.partitions CSV match it.\n"
            f"{BAR}\n"
        )
        env.Exit(1)
        return

    if size > max_bytes:
        print(
            f"\n{BAR}\n"
            f"  ❌ FIRMWARE BINARY TOO LARGE!\n"
            f"  Size:  {size_kb:.1f} KB ({pct}% of {max_kb:.0f} KB limit)\n"
            f"  Limit: {max_kb:.0f} KB — '{partition}' partition\n"
            f"\n"
            f"  The binary will not fit. Reduce code size before proceeding.\n"
            f"{BAR}\n"
        )
        env.Exit(1)
    elif size > warn_bytes:
        print(
            f"\n{BAR}\n"
            f"  ⚠️  FIRMWARE BINARY SIZE WARNING\n"
            f"  Size:  {size_kb:.1f} KB ({pct}% of {max_kb:.0f} KB limit)\n"
            f"  Limit: {max_kb:.0f} KB — '{partition}' partition\n"
            f"\n"
            f"  Past {DEFAULT_WARN_PERCENT}% of the partition. Monitor size growth.\n"
            f"{BAR}\n"
        )
    else:
        print(
            f"[check_size] ✅ {firmware} size OK: "
            f"{size_kb:.1f} KB / {max_kb:.0f} KB ({pct}% of '{partition}')"
        )


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", check_firmware_size)  # noqa: F821
