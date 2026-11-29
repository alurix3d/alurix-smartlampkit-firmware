// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee OTA / device identity (BUG-153)
 *
 * THE identity of this product on a Zigbee network, chosen ONCE and now
 * permanent (ota-architecture.md §3.4, D8.2 — devices reporting an old code
 * never see images keyed to a new one; this is a pre-manufacturing gate).
 * Collision sweep of the public indexes (Koenkk/zigbee-OTA,
 * zigbee-herdsman-converters) completed 2026-08-26, recorded on BUG-153.
 *
 * The Python side of the pipeline carries the same values in
 * firmware/scripts/manifest_dialects.py (ZIGBEE_MANUFACTURER_CODE /
 * ZIGBEE_IMAGE_TYPE / ZIGBEE_MODEL_ID); the host suite
 * test_build_zigbee_ota.py parses this header and fails if the two ever
 * drift. Change neither — but if a Phase-2 product line ever needs a new
 * image type, change both in the same commit.
 */

#pragma once

/** OTA header + OTA cluster manufacturer code. Custom/unofficial (no CSA
 *  membership, D8.2) — deliberately distinct from real vendor codes
 *  (0x1037 is NXP's, 0x131B is Espressif's). Decimal 64044. */
#define ALURIX_ZB_MANUFACTURER_CODE  0xFA2C

/** OTA image type distinguishing this product (the lamp). Decimal 4112. */
#define ALURIX_ZB_IMAGE_TYPE         0x1010

/** Bench-only OTA image type, advertised and accepted ONLY by
 *  CONFIG_SMARTLAMP_TEST_API builds (BUG-314). The bench OTA packages carry
 *  it, so a coordinator's compatibility check (manufacturer + image type)
 *  never lists them for a real lamp — not even as a blocked candidate, which
 *  is what ZHA's update entity used to display. It is never published, and
 *  shipped builds cannot select it (check_shipped_config.py rejects
 *  TEST_API). The selection lives in main.c, not here: the host suite's mock
 *  sdkconfig.h enables TEST_API, so a switch in this header would silently
 *  put every host build on the bench type. Decimal 45072. */
#define ALURIX_ZB_IMAGE_TYPE_BENCH   0xB010

/** ZCL Basic-cluster ModelIdentifier — the plain string. Coordinators and
 *  the Z2M/ZHA device definitions match on it (index entries carry it as
 *  modelId). */
#define ALURIX_ZB_MODEL_IDENTIFIER   "Alurix-Lamp-01"

/** The same model identifier as a ZCL character string (length-prefixed
 *  Pascal string, as the Basic cluster attribute wants it).
 *  0x0E == strlen("Alurix-Lamp-01"). */
#define ALURIX_ZB_MODEL_IDENTIFIER_ZCL  "\x0E" "Alurix-Lamp-01"

/** Hardware version reported by the OTA client variable set (uint16,
 *  major.minor packed a byte each): Rev B = 2.0. */
#define ALURIX_ZB_HW_VERSION         0x0200
