// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee OTA image accept/reject policy (BUG-154)
 *
 * The pure decision at the heart of the OTA client: given the identity
 * tuple an OTA server offers (QueryNextImageResponse, and again in the
 * ImageBlock stream's file header), decide whether this device should
 * take the image. No SDK types, no I/O — host-tested in
 * firmware/tests/host/test_zb_ota_accept.c.
 *
 * Policy (ota-architecture.md §3.4 + D1.2's strictly-newer rule applied
 * to the packed fileVersion):
 *   - manufacturer code must equal ALURIX_ZB_MANUFACTURER_CODE
 *   - image type must equal the type this build runs under — the caller
 *     passes it: ALURIX_ZB_IMAGE_TYPE, or ALURIX_ZB_IMAGE_TYPE_BENCH on a
 *     test-API build (BUG-314)
 *   - file version must be STRICTLY greater than the running packed
 *     version (equal or older ⇒ downgrade refusal; downgrades belong to
 *     the flash tool / USB, never to OTA)
 *
 * Wrong-chip images are not decided here: the ZCL header carries no chip
 * field. They are rejected by esp_ota_end()'s image validation (magic +
 * chip id) before the boot partition ever changes.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Identity tuple of an offered OTA image (from the ZCL OTA file header /
 *  QueryNextImageResponse). */
typedef struct {
    uint16_t manufacturer_code;
    uint16_t image_type;
    uint32_t file_version;      /**< packed 0x00MMmmpp (D1.4) */
} zb_ota_image_identity_t;

typedef enum {
    ZB_OTA_ACCEPT = 0,
    ZB_OTA_REJECT_MANUFACTURER,   /**< not our manufacturer code */
    ZB_OTA_REJECT_IMAGE_TYPE,     /**< our manufacturer, different product */
    ZB_OTA_REJECT_DOWNGRADE,      /**< version not strictly greater (equal counts) */
} zb_ota_verdict_t;

/**
 * Evaluate an offered image against this device's identity and running
 * firmware version.
 *
 * @param offered              Offered image identity (NULL ⇒ reject as
 *                             manufacturer mismatch — never accept blind).
 * @param running_image_type   The OTA image type this build advertises
 *                             (BUG-314: production or bench).
 * @param running_file_version This build's FIRMWARE_VERSION_PACKED.
 * @return ZB_OTA_ACCEPT only when all three checks pass; identity is
 *         checked before version, so a foreign image never reports
 *         "downgrade".
 */
zb_ota_verdict_t zb_ota_evaluate_image(const zb_ota_image_identity_t *offered,
                                       uint16_t running_image_type,
                                       uint32_t running_file_version);

/** Short human-readable verdict name for logs ("accept", "wrong-manufacturer", …). */
const char *zb_ota_verdict_name(zb_ota_verdict_t verdict);

/**
 * Is an OTA STATUS_BUSY notification terminal for the client's transfer
 * state?
 *
 * The SDK defines STATUS_BUSY as "another download is in progress, deny
 * new image": it announces a REJECTED SECOND OFFER, not the end of the
 * transfer already running — ZBOSS keeps streaming the current one. So
 * while a transfer is active, BUSY must be ignored (resetting would
 * esp_ota_abort a live download and un-dim the LEDs mid-flash). With no
 * transfer active there is nothing to protect, and treating it as
 * terminal keeps the state machine's cleanup funnel closed.
 */
bool zb_ota_busy_is_terminal(bool transfer_in_progress);

/**
 * Delay before the next OTA-server discovery attempt (BUG-311).
 *
 * The client is armed from the application (Match Descriptor for the OTA
 * cluster, then the query request); when the coordinator does not answer —
 * no OTA server, ZDO timeout, stack busy — we retry, doubling from 30 s and
 * capping at one hour so a coordinator without an OTA server costs a single
 * frame an hour at most, forever. Pure: attempt 0 is the first retry.
 */
uint32_t zb_ota_discovery_retry_ms(unsigned attempt);

/**
 * Should discovery failure `attempt` (0-based, the same count
 * zb_ota_discovery_retry_ms takes) be written to the persistent event log?
 * (BUG-348)
 *
 * A lamp on a coordinator with no OTA server fails discovery forever, so
 * logging every retry would put one line an hour into flash for the life of
 * the lamp and push everything else out of the 2 KB RAM ring. Logging none
 * — the old behaviour — left such a lamp with no record at all. The rule:
 * the first failure, the first retry at the one-hour cap, and then every
 * 24th retry at the cap (once a day). Pure.
 */
bool zb_ota_discovery_should_log(unsigned attempt);

#ifdef __cplusplus
}
#endif
