#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Alurix Smart Lamp Kit — Zigbee OTA package builder (BUG-147)

Wraps a built zigbee firmware.bin in the standard ZCL OTA upgrade file
format (Zigbee Cluster Library spec §11.4): the 56-byte OTA header followed
by a single Upgrade Image sub-element carrying the ESP application image
verbatim. The result is the `.ota` **package** of the artifact taxonomy
(ota-architecture.md §4.5) — what Zigbee2MQTT/ZHA coordinators serve and
what the device-side handler in firmware/zigbee/src/main.c consumes.

Pure-Python by design (no esp-zigbee-sdk tooling to pin: the managed
component ships libraries and headers, not an image builder). The header
layout is host-tested byte-exactly in
firmware/tests/host/test_build_zigbee_ota.py.

Identity (manufacturer code / image type) and the packed fileVersion come
from manifest_dialects.py — the same constants the Z2M index entry emitter
uses, so the package and the index that points at it cannot drift. The C
side's copy (firmware/zigbee/src/zb_identity.h) is held consistent by the
same host test.

Layout (all fields little-endian):

  offset  size  field
  ------  ----  -----------------------------------------------
       0     4  OTA upgrade file identifier   0x0BEEF11E
       4     2  OTA header version            0x0100
       6     2  OTA header length             56 (no optional fields)
       8     2  OTA header field control      0x0000
      10     2  Manufacturer code             0xFA2C
      12     2  Image type                    0x1010
      14     4  File version                  0x00MMmmpp (D1.4)
      18     2  Zigbee stack version          0x0002 (ZigBee PRO)
      20    32  OTA header string             NUL-padded
      52     4  Total image size              56 + 6 + len(firmware.bin)
      56     2  Sub-element tag               0x0000 (Upgrade Image)
      58     4  Sub-element length            len(firmware.bin)
      62     …  firmware.bin                  verbatim

Usage:
    python3 build_zigbee_ota.py --bin firmware.bin --version 1.1.0 \
        --out alurix-lamp.ota

`--image-type bench` stamps the bench-only image type (0xB010, BUG-314)
instead of the product's 0x1010. Only the bench package set uses it
(firmware/tests/device/build_zigbee_ota_images.sh); a release never does.
"""

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from manifest_dialects import (  # noqa: E402
    ManifestError,
    ZIGBEE_IMAGE_TYPE,
    ZIGBEE_IMAGE_TYPE_BENCH,
    ZIGBEE_MANUFACTURER_CODE,
    ZIGBEE_MODEL_ID,
    ZIGBEE_OTA_DEFAULT_FILENAME,
    pack_file_version,
)

__all__ = [
    "OTA_FILE_IDENTIFIER",
    "OTA_HEADER_VERSION",
    "OTA_HEADER_LENGTH",
    "OTA_STACK_VERSION_PRO",
    "OTA_TAG_UPGRADE_IMAGE",
    "ota_header_string",
    "build_ota_image",
    "parse_ota_header",
]

OTA_FILE_IDENTIFIER = 0x0BEEF11E   # ZCL §11.4.2.1
OTA_HEADER_VERSION = 0x0100        # ZCL §11.4.2.2
OTA_HEADER_LENGTH = 56             # no optional fields (field control 0)
OTA_FIELD_CONTROL = 0x0000
OTA_STACK_VERSION_PRO = 0x0002     # ZigBee PRO
OTA_HEADER_STRING_LEN = 32
OTA_TAG_UPGRADE_IMAGE = 0x0000
OTA_ELEMENT_HEADER_LEN = 6         # u16 tag + u32 length

ESP_IMAGE_MAGIC = 0xE9             # first byte of every ESP app image


def ota_header_string(version: str) -> str:
    """The human-readable 32-char header string: model + bare version.
    Also emitted (verbatim, unpadded) as the Z2M index entry's
    otaHeaderString field."""
    packed = pack_file_version(version)  # validates the version shape
    bare = f"{(packed >> 16) & 0xFF}.{(packed >> 8) & 0xFF}.{packed & 0xFF}"
    s = f"{ZIGBEE_MODEL_ID} v{bare}"
    if len(s) > OTA_HEADER_STRING_LEN:
        raise ManifestError(f"OTA header string {s!r} exceeds 32 characters")
    return s


def build_ota_image(firmware: bytes, version: str,
                    manufacturer_code: int = ZIGBEE_MANUFACTURER_CODE,
                    image_type: int = ZIGBEE_IMAGE_TYPE) -> bytes:
    """Return the complete .ota file for one firmware image (bytes in,
    bytes out — deterministic, no I/O)."""
    if not firmware:
        raise ManifestError("firmware image is empty")
    if firmware[0] != ESP_IMAGE_MAGIC:
        raise ManifestError(
            f"firmware image does not start with the ESP image magic 0x{ESP_IMAGE_MAGIC:02X} "
            f"(got 0x{firmware[0]:02X}) — is this a real firmware.bin?")

    file_version = pack_file_version(version)
    total_size = OTA_HEADER_LENGTH + OTA_ELEMENT_HEADER_LEN + len(firmware)
    header = struct.pack(
        "<IHHHHHIH32sI",
        OTA_FILE_IDENTIFIER,
        OTA_HEADER_VERSION,
        OTA_HEADER_LENGTH,
        OTA_FIELD_CONTROL,
        manufacturer_code,
        image_type,
        file_version,
        OTA_STACK_VERSION_PRO,
        ota_header_string(version).encode("ascii"),  # NUL-padded by 32s
        total_size,
    )
    assert len(header) == OTA_HEADER_LENGTH
    element = struct.pack("<HI", OTA_TAG_UPGRADE_IMAGE, len(firmware))
    return header + element + firmware


def parse_ota_header(data: bytes) -> dict:
    """Parse the fixed OTA header (for tests and inspection)."""
    if len(data) < OTA_HEADER_LENGTH + OTA_ELEMENT_HEADER_LEN:
        raise ManifestError("data shorter than an OTA header + element header")
    (file_id, header_version, header_length, field_control, manufacturer_code,
     image_type, file_version, stack_version, header_string,
     total_size) = struct.unpack("<IHHHHHIH32sI", data[:OTA_HEADER_LENGTH])
    tag, element_length = struct.unpack(
        "<HI", data[OTA_HEADER_LENGTH:OTA_HEADER_LENGTH + OTA_ELEMENT_HEADER_LEN])
    return {
        "file_id": file_id,
        "header_version": header_version,
        "header_length": header_length,
        "field_control": field_control,
        "manufacturer_code": manufacturer_code,
        "image_type": image_type,
        "file_version": file_version,
        "stack_version": stack_version,
        "header_string": header_string.rstrip(b"\x00").decode("ascii"),
        "total_size": total_size,
        "element_tag": tag,
        "element_length": element_length,
    }


def _parse_u16(value: str, flag_name: str) -> int:
    """Parse an integer or 0xHEX string into a 16-bit unsigned integer."""
    try:
        parsed = int(str(value), 0)
    except ValueError as exc:
        raise ManifestError(
            f"{flag_name} must be an integer or 0xHEX value, got {value!r}"
        ) from exc
    if not (0 <= parsed <= 0xFFFF):
        raise ManifestError(
            f"{flag_name} out of u16 range (0..0xFFFF): {value!r}"
        )
    return parsed


def main(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--bin", required=True,
                        help="built zigbee firmware.bin")
    parser.add_argument("--version", required=True,
                        help="release version X.Y.Z (leading 'v' ok)")
    parser.add_argument("--out", default=ZIGBEE_OTA_DEFAULT_FILENAME,
                        help=f"output .ota path (default {ZIGBEE_OTA_DEFAULT_FILENAME})")
    parser.add_argument("--manufacturer-code", default=None,
                        help="manufacturer code to stamp (int or 0xHEX; "
                             f"default 0x{ZIGBEE_MANUFACTURER_CODE:04X}). Bench "
                             "only: the ZB-OTA fixture's foreign.ota (ZB-22)")
    parser.add_argument("--image-type", choices=("production", "bench"),
                        default="production",
                        help="image type to stamp: the product's (default) or "
                             "the bench-only type for test-API builds (BUG-314)")
    args = parser.parse_args(argv)
    manufacturer_code = (
        ZIGBEE_MANUFACTURER_CODE
        if args.manufacturer_code is None
        else _parse_u16(args.manufacturer_code, "--manufacturer-code")
    )
    image_type = (ZIGBEE_IMAGE_TYPE_BENCH if args.image_type == "bench"
                  else ZIGBEE_IMAGE_TYPE)

    bin_path = Path(args.bin)
    if not bin_path.is_file():
        raise ManifestError(f"--bin {bin_path} does not exist")
    out_path = Path(args.out)
    if not out_path.name.endswith(".ota"):
        raise ManifestError(f"--out must be a .ota path, got {out_path}")

    ota = build_ota_image(bin_path.read_bytes(), args.version,
                          manufacturer_code=manufacturer_code,
                          image_type=image_type)
    out_path.write_bytes(ota)

    summary = {
        "out": str(out_path),
        "size": len(ota),
        "sha256": hashlib.sha256(ota).hexdigest(),
        "sha512": hashlib.sha512(ota).hexdigest(),
        "fileVersion": pack_file_version(args.version),
        "manufacturerCode": manufacturer_code,
        "imageType": image_type,
        "otaHeaderString": ota_header_string(args.version),
    }
    print(json.dumps(summary, indent=2))
    return summary


if __name__ == "__main__":
    main()
