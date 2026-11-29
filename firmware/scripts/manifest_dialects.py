#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Alurix Smart Lamp Kit — Manifest Dialect Generation (BUG-146)

One release, four manifest dialects, one generator family (ota-architecture.md
§3, D2.1): every delivery channel gets its manifest in the format its
ecosystem expects, all derived from the SAME release data so the dialects
cannot drift from each other (§4 — "machine-generated, never hand-edited").

This module produces the three per-channel dialects; the fourth (the portal's
aggregate manifest, §3.1) lives in generate_manifest.py and shares its
entry-construction core (`aggregate_entry`) with this module.

| Dialect   | Published at                          | Format authority              |
|-----------|---------------------------------------|-------------------------------|
| runtime   | <base>/custom-wifi/manifest.json      | §3.2, D2.3 (ours)             |
| esphome   | <base>/esphome/manifest.json          | ESPHome's http_request update |
|           |                                       | parser (D7.1; see below)      |
| z2m       | <base>/zigbee/index.json (rung 1) and | Koenkk/zigbee-OTA index entry |
|           | upstream index PRs (rung 2)           | shape (§3.4, D8.4)            |

ESPHome dialect — VERIFIED against the shipped parser, not guessed
------------------------------------------------------------------
ESPHome 2026.4.4, components/http_request/update/http_request_update.cpp,
HttpRequestUpdate::update_task (lines 136–168). Fields the updater reads:

- top-level: `name` (str, required), `version` (str, required),
  `builds` (array, required)                              [lines 137–143]
- per build: `chipFamily` (str, required); the build whose chipFamily equals
  the compiled-in ESPHOME_VARIANT is selected             [lines 147–151]
- selected build: `ota` (object, required) with `path` (str, required) and
  `md5` (str, required); optional `summary`, `release_url` [lines 152–167]
- an `ota.path` containing "http" is used as-is; otherwise it is resolved
  relative to the manifest URL                            [lines 184–193]
- version comparison is STRING EQUALITY against the device's
  ESPHOME_PROJECT_VERSION (line 223) — the manifest must carry the exact
  bare X.Y.Z that build.sh injects from the tag (D7.4)

ESPHOME_VARIANT for the ESP32-C6 is "ESP32-C6" (components/esp32/const.py
line 48 `VARIANT_FRIENDLY[VARIANT_ESP32C6]`, injected by
components/esp32/__init__.py line 1711). Integrity on this channel is
TLS + MD5 — ESPHome's updater verifies md5 only — accepted explicitly (D7.2),
which is why this dialect carries an md5 where every other carries sha256.

Z2M dialect — mirrored from the live Koenkk/zigbee-OTA index
------------------------------------------------------------
Fetched https://raw.githubusercontent.com/Koenkk/zigbee-OTA/master/index.json
on 2026-08-25 (898 entries). Fields on EVERY entry: fileName, fileVersion,
fileSize, url, imageType, manufacturerCode, sha512, otaHeaderString.
Optional fields we also emit: modelId, manufacturerName (array).
`otaHeaderString` lives inside the .ota file's Zigbee OTA header, which
BUG-147's package builder produces — until it lands, the entry omits that
field (Z2M matches images on manufacturerCode/imageType/fileVersion and
verifies sha512; otaHeaderString is informational, not a match key).

Optional `minFileVersion` / `maxFileVersion` (BUG-309): the index format's
CURRENT-version window — zigpy's z2m provider maps them to
min/max_current_file_version and `check_version()` refuses the image
whenever the querying device's running fileVersion lies outside the window,
independently of the image's own version (zigpy/ota/providers.py
BaseZ2MProvider._load_z2m_index; zigpy/ota/__init__.py check_version —
verified in zigpy 2.1.0, the release HA 2026.9's zha pins). Production
entries NEVER carry a window (a customer on any older release must be
offered the update); it exists for the bench fixture, which pins every
served entry to the low-stamped DUT so the family's real lamps on the
shared household coordinator can never match a bench package.

The .ota FILE itself is BUG-147 (Phase 6): this module takes the artifact's
path/hash/size as input and emits only the index entry.

Usage:
    python3 manifest_dialects.py runtime --firmware custom-wifi \
        --version 1.3.0 --sha256 <hex64> --size 998244 \
        --summary "Fixed color temperature drift" \
        --released-at 2026-09-01T17:00:00Z --base-url https://ota.alurix.io
    python3 manifest_dialects.py esphome --firmware esphome --version 1.2.0 \
        --sha256 <hex64> --md5 <hex32> --size 1140736 \
        --base-url https://ota.alurix.io
    python3 manifest_dialects.py z2m --version 1.1.0 \
        --ota-path .../alurix-lamp.ota --base-url https://ota.alurix.io

All three print the JSON document/entry to stdout. The importable pure
functions (`runtime_manifest`, `esphome_manifest`, `z2m_index_entry`,
`pack_file_version`) carry no I/O and are host-tested in
firmware/tests/host/test_manifest_dialects.py.
"""

import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from manifest_core import (  # noqa: E402
    ManifestError,
    aggregate_entry,
    bare_semver,
    prod_key,
    sha256_file,
)

__all__ = [
    "pack_file_version",
    "runtime_manifest",
    "esphome_manifest",
    "z2m_index_entry",
    "Z2M_MIN_CURRENT_VERSION_KEY",
    "Z2M_MAX_CURRENT_VERSION_KEY",
    "versioned_url",
    "aggregate_entry",
]

# ESPHome's compiled-in ESPHOME_VARIANT for our chip — the chipFamily string
# the parser matches builds against (see module docstring for provenance).
ESPHOME_CHIP_FAMILY = "ESP32-C6"

# Zigbee OTA image identity (§3.4, D8.2) — DECIDED AND PERMANENT: collision
# sweep of Koenkk/zigbee-OTA + zigbee-herdsman-converters completed
# 2026-08-26, recorded on BUG-153. The C copy lives in
# firmware/zigbee/src/zb_identity.h; test_build_zigbee_ota.py fails if the
# two drift. Devices reporting these values never see images keyed to
# different ones — do not change.
ZIGBEE_MANUFACTURER_CODE = 0xFA2C   # 64044 — custom/unofficial (D8.2)
ZIGBEE_IMAGE_TYPE = 0x1010          # 4112
# Bench-only image type (BUG-314): stamped on the bench OTA packages and
# advertised only by CONFIG_SMARTLAMP_TEST_API builds, so a coordinator never
# lists a bench package for a real lamp. Never published. C copy:
# ALURIX_ZB_IMAGE_TYPE_BENCH in zb_identity.h (drift-tested the same way).
ZIGBEE_IMAGE_TYPE_BENCH = 0xB010    # 45072
ZIGBEE_MODEL_ID = "Alurix-Lamp-01"
ZIGBEE_MANUFACTURER_NAME = ["Alurix"]
ZIGBEE_OTA_DEFAULT_FILENAME = "alurix-lamp.ota"

# The z2m index's current-version window keys, exactly as zigpy's z2m
# provider reads them (BaseZ2MProvider._load_z2m_index, zigpy 2.1.0):
#   minFileVersion → min_current_file_version
#   maxFileVersion → max_current_file_version
# Bench-fixture only (BUG-309); see z2m_index_entry.
Z2M_MIN_CURRENT_VERSION_KEY = "minFileVersion"
Z2M_MAX_CURRENT_VERSION_KEY = "maxFileVersion"


def _bare_version(version: str) -> str:
    """Normalize a version to bare X.Y.Z (D1.2), accepting an optional
    leading 'v'. Describe suffixes (-N-g<hash>, -dirty) are refused, never
    sanitized — delegated to generate_manifest.bare_semver so every dialect
    shares one refusal path."""
    v = (version or "").strip()
    return bare_semver(v if v.startswith("v") else "v" + v)


def _hex_digest(value: str, nibbles: int, what: str) -> str:
    v = (value or "").strip().lower()
    if not re.fullmatch(rf"[0-9a-f]{{{nibbles}}}", v):
        raise ManifestError(
            f"{what} must be {nibbles} lowercase hex characters, got {value!r}")
    return v


def _base(base_url: str) -> str:
    b = (base_url or "").rstrip("/")
    if not b.startswith(("https://", "http://")):
        raise ManifestError(f"base_url must be an http(s) URL, got {base_url!r}")
    return b


def versioned_url(base_url: str, firmware: str, version: str,
                  filename: str = "firmware.bin") -> str:
    """<base>/<fw>/<X.Y.Z>/<filename> — the immutable versioned key layout
    (§4), built on generate_manifest.prod_key so the CDN layout has exactly
    one definition."""
    key = prod_key(firmware, _bare_version(version))
    if filename != "firmware.bin":
        key = key.rsplit("/", 1)[0] + f"/{filename}"
    return f"{_base(base_url)}/{key}"


def pack_file_version(version: str) -> int:
    """D1.4: byte-pack a semver into the Zigbee OTA fileVersion.

    vMM.mm.pp → 0x00MMmmpp  (v1.2.3 → 0x00010203, v0.4.0 → 0x00000400).
    Each component occupies one byte; a component > 255 cannot be packed and
    is refused rather than truncated — a wrapped fileVersion would compare
    LOWER than the release before it, and coordinators would never offer it.
    """
    v = _bare_version(version)
    major, minor, patch = (int(p) for p in v.split("."))
    for name, comp in (("major", major), ("minor", minor), ("patch", patch)):
        if comp > 255:
            raise ManifestError(
                f"version component {name}={comp} exceeds 255 and cannot be "
                f"byte-packed into a Zigbee fileVersion (D1.4)")
    return (major << 16) | (minor << 8) | patch


def runtime_manifest(firmware: str, version: str, base_url: str,
                     sha256: str, size: int, summary: str = "",
                     released_at: str = "") -> dict:
    """§3.2 / D2.3: the runtime manifest custom-wifi polls at
    GET <base>/custom-wifi/manifest.json. Clients ignore unknown fields, so
    additions are non-breaking — but these seven are the contract."""
    v = _bare_version(version)
    return {
        "name": firmware,
        "version": v,
        "url": versioned_url(base_url, firmware, v),
        "sha256": _hex_digest(sha256, 64, "sha256"),
        "size": int(size),
        "summary": summary or "",
        "released_at": released_at or "",
    }


def esphome_manifest(firmware: str, version: str, base_url: str,
                     md5: str, summary: str = "",
                     release_url: str = "") -> dict:
    """§3.3 / D7.1: ESPHome's own manifest dialect, exactly the fields its
    http_request update parser reads (verified — see module docstring).

    The `ota.path` is emitted absolute: the parser uses any path containing
    "http" verbatim, and an absolute URL cannot be broken by a manifest
    being mirrored or fetched from an unexpected location. md5-only
    integrity is this channel's accepted model (D7.2); TLS covers transport.
    """
    v = _bare_version(version)
    ota = {
        "path": versioned_url(base_url, firmware, v),
        "md5": _hex_digest(md5, 32, "md5"),
    }
    # Optional fields the parser reads when present (lines 164–167).
    if summary:
        ota["summary"] = summary
    if release_url:
        ota["release_url"] = release_url
    return {
        "name": firmware,
        "version": v,
        "builds": [
            {"chipFamily": ESPHOME_CHIP_FAMILY, "ota": ota},
        ],
    }


def z2m_index_entry(version: str, base_url: str, sha512: str,
                    file_size: int,
                    file_name: str = ZIGBEE_OTA_DEFAULT_FILENAME,
                    ota_header_string: str = "",
                    current_version_window: "tuple[int, int] | None" = None,
                    ) -> dict:
    """§3.4 rung 1 / D8.4: one Koenkk/zigbee-OTA-format index entry for the
    self-hosted index at <base>/zigbee/index.json — and, verbatim, for the
    rung-2 upstream PRs. Field shape mirrored from the live index (fetched
    2026-08-25; see module docstring). The .ota artifact is BUG-147's
    build_zigbee_ota.py output — its path/hash/size (and, optionally, the
    otaHeaderString its summary reports) are inputs here. otaHeaderString
    is informational, not a match key; omitted when not provided.

    current_version_window=(min, max) emits minFileVersion/maxFileVersion
    (BUG-309, module docstring): the running-version window a device must
    be inside to be offered this image. Bench-fixture only — production
    never sets it, and the entry is byte-identical to before when unset."""
    v = _bare_version(version)
    window = None
    if current_version_window is not None:
        try:
            lo, hi = (int(x) for x in current_version_window)
        except (TypeError, ValueError):
            raise ManifestError(
                f"current_version_window must be (min, max) ints, got "
                f"{current_version_window!r}")
        if lo < 0 or hi < lo:
            raise ManifestError(
                f"current_version_window must satisfy 0 <= min <= max, got "
                f"({lo}, {hi})")
        window = (lo, hi)
    if not file_name.endswith(".ota"):
        raise ManifestError(
            f"z2m entries index .ota packages, got file_name={file_name!r} "
            f"(the plain firmware.bin is not a Zigbee OTA image — §4.5)")
    entry = {
        "fileName": file_name,
        "fileVersion": pack_file_version(v),
        "fileSize": int(file_size),
        "url": versioned_url(base_url, "zigbee", v, filename=file_name),
        "imageType": ZIGBEE_IMAGE_TYPE,
        "manufacturerCode": ZIGBEE_MANUFACTURER_CODE,
        "sha512": _hex_digest(sha512, 128, "sha512"),
        "modelId": ZIGBEE_MODEL_ID,
        "manufacturerName": list(ZIGBEE_MANUFACTURER_NAME),
    }
    if ota_header_string:
        entry["otaHeaderString"] = ota_header_string
    if window is not None:
        entry[Z2M_MIN_CURRENT_VERSION_KEY] = window[0]
        entry[Z2M_MAX_CURRENT_VERSION_KEY] = window[1]
    return entry


def md5_file(path: Path) -> str:
    h = hashlib.md5()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(8192), b""):
            h.update(chunk)
    return h.hexdigest()


def sha512_file(path: Path) -> str:
    h = hashlib.sha512()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(8192), b""):
            h.update(chunk)
    return h.hexdigest()


def main(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("dialect", choices=("runtime", "esphome", "z2m"),
                        help="which channel's manifest dialect to emit")
    parser.add_argument("--firmware", default="",
                        help="firmware name (runtime/esphome dialects)")
    parser.add_argument("--version", required=True,
                        help="bare release version X.Y.Z (leading 'v' ok)")
    parser.add_argument("--base-url", required=True,
                        help="CDN base URL, e.g. https://ota.alurix.io")
    parser.add_argument("--sha256", default="",
                        help="artifact sha256 (runtime dialect)")
    parser.add_argument("--size", type=int, default=None,
                        help="artifact size in bytes")
    parser.add_argument("--summary", default="",
                        help="one-line release summary")
    parser.add_argument("--released-at", default="",
                        help="release timestamp, ISO-8601 UTC (runtime)")
    parser.add_argument("--md5", default="",
                        help="artifact md5 (esphome dialect, D7.2); computed "
                             "from --bin-path when omitted")
    parser.add_argument("--bin-path", default="",
                        help="local firmware.bin — hashes/size are computed "
                             "from it when the explicit flags are omitted")
    parser.add_argument("--release-url", default="",
                        help="release-notes URL (esphome dialect, optional)")
    parser.add_argument("--ota-path", default="",
                        help=".ota package path (z2m dialect) — sha512, size "
                             "and fileName come from it when it exists")
    parser.add_argument("--sha512", default="",
                        help=".ota sha512 (z2m dialect) when --ota-path is "
                             "not a local file")
    args = parser.parse_args(argv)

    bin_path = Path(args.bin_path) if args.bin_path else None
    if bin_path and not bin_path.exists():
        raise ManifestError(f"--bin-path {bin_path} does not exist")

    def need(value, flag, computed=None):
        if value not in ("", None):
            return value
        if computed is not None:
            return computed
        raise ManifestError(f"{args.dialect} dialect requires {flag}")

    if args.dialect == "runtime":
        doc = runtime_manifest(
            firmware=need(args.firmware, "--firmware"),
            version=args.version, base_url=args.base_url,
            sha256=need(args.sha256, "--sha256 (or --bin-path)",
                        sha256_file(bin_path) if bin_path else None),
            size=need(args.size, "--size (or --bin-path)",
                      bin_path.stat().st_size if bin_path else None),
            summary=args.summary, released_at=args.released_at)
    elif args.dialect == "esphome":
        doc = esphome_manifest(
            firmware=need(args.firmware, "--firmware"),
            version=args.version, base_url=args.base_url,
            md5=need(args.md5, "--md5 (or --bin-path)",
                     md5_file(bin_path) if bin_path else None),
            summary=args.summary, release_url=args.release_url)
    else:  # z2m
        ota_path = Path(args.ota_path) if args.ota_path else None
        ota_file = ota_path if (ota_path and ota_path.exists()) else None
        doc = z2m_index_entry(
            version=args.version, base_url=args.base_url,
            sha512=need(args.sha512, "--sha512 (or a local --ota-path)",
                        sha512_file(ota_file) if ota_file else None),
            file_size=need(args.size, "--size (or a local --ota-path)",
                           ota_file.stat().st_size if ota_file else None),
            file_name=ota_path.name if ota_path
            else ZIGBEE_OTA_DEFAULT_FILENAME)

    print(json.dumps(doc, indent=2))
    return doc


if __name__ == "__main__":
    main()
