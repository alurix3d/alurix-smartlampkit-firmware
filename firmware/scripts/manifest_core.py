#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""
manifest_core.py — what the manifest writers share, with no upload or network code.

generate_manifest.py (the private staging and publish pipeline) and
manifest_dialects.py (exported with the firmware, since build_zigbee_ota.py needs
it) both build on these, so the layouts they produce cannot drift. It was split out
of generate_manifest.py for the public repo: that script holds bucket names and
upload logic and stays private, and this file is what a recipient needs from it.
"""

import hashlib
import re
from pathlib import Path

# Firmware → target OTA partition
FIRMWARE_SLOTS = {
    "custom-wifi": "ota_0",
    "esphome":     "ota_0",
    "zigbee":      "ota_1",
    "portal":      "factory",
}


class ManifestError(SystemExit):
    """Fatal manifest-generation error (carries the message as exit status)."""

    def __init__(self, message):
        super().__init__(f"❌ {message}")


def bare_semver(describe: str) -> str:
    """Reduce a tag-exact `git describe` to the bare X.Y.Z a manifest carries.

    D1.2: manifests carry bare semver only, and release builds must come from
    clean, tag-exact checkouts — a describe with a `-N-g<hash>` distance or a
    `-dirty` suffix is refused, never sanitized. (And the word `dirty` must
    never appear on a customer-visible surface.)
    """
    d = (describe or "").strip()
    m = re.fullmatch(r"v(\d+\.\d+\.\d+)", d)
    if not m:
        raise ManifestError(
            f"not a tag-exact release checkout (git describe: {d!r}). "
            f"Production publishes only from a clean checkout of a vX.Y.Z tag "
            f"(ota-architecture.md §2)."
        )
    return m.group(1)


def prod_key(fw_name: str, version: str) -> str:
    """The immutable versioned object key for a firmware release (§4)."""
    return f"{fw_name}/{version}/firmware.bin"


def aggregate_entry(fw_name: str, version: str, url: str,
                    sha256: str, size: int) -> dict:
    """One portal-contract v1 aggregate entry (§3.1).

    The single construction point for the {name, version, slot, url, sha256,
    size} shape: both the staging and --prod flows build their entries here,
    and manifest_dialects.py (BUG-146) reuses it so the aggregate dialect can
    never drift from the portal contract. Field ORDER is part of the pinned
    behavior — serialized manifests are byte-compared in the publish flow.
    """
    return {
        "name": fw_name,
        "version": version,
        "slot": FIRMWARE_SLOTS[fw_name],
        "url": url,
        "sha256": sha256,
        "size": size,
    }


def sha256_file(path: Path) -> str:
    """Compute SHA-256 hash of a file."""
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(8192), b""):
            h.update(chunk)
    return h.hexdigest()
