// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee OTA image accept/reject policy (BUG-154)
 *
 * Pure logic — see zb_ota_accept.h for the policy statement. Host-tested
 * in firmware/tests/host/test_zb_ota_accept.c.
 */

#include "zb_ota_accept.h"
#include "zb_identity.h"

#include <stddef.h>

zb_ota_verdict_t zb_ota_evaluate_image(const zb_ota_image_identity_t *offered,
                                       uint16_t running_image_type,
                                       uint32_t running_file_version)
{
    if (offered == NULL || offered->manufacturer_code != ALURIX_ZB_MANUFACTURER_CODE) {
        return ZB_OTA_REJECT_MANUFACTURER;
    }
    if (offered->image_type != running_image_type) {
        return ZB_OTA_REJECT_IMAGE_TYPE;
    }
    /* Strictly greater (D1.2 applied to the packed fileVersion, D1.4):
     * equal is a re-offer of what we already run, older is a downgrade —
     * both refused. */
    if (offered->file_version <= running_file_version) {
        return ZB_OTA_REJECT_DOWNGRADE;
    }
    return ZB_OTA_ACCEPT;
}

bool zb_ota_busy_is_terminal(bool transfer_in_progress)
{
    /* BUSY = "another download in progress, deny NEW image" — a rejected
     * second offer. It never ends the transfer that is actually running. */
    return !transfer_in_progress;
}

#define ZB_OTA_DISCOVERY_RETRY_FIRST_MS   (30u * 1000u)
#define ZB_OTA_DISCOVERY_RETRY_CAP_MS     (60u * 60u * 1000u)

uint32_t zb_ota_discovery_retry_ms(unsigned attempt)
{
    uint32_t delay = ZB_OTA_DISCOVERY_RETRY_FIRST_MS;
    for (unsigned i = 0; i < attempt; i++) {
        if (delay >= ZB_OTA_DISCOVERY_RETRY_CAP_MS / 2u) {
            return ZB_OTA_DISCOVERY_RETRY_CAP_MS;
        }
        delay *= 2u;
    }
    return delay;
}

/* BUG-348: one persistent line a day once discovery is failing at the cap. */
#define ZB_OTA_DISCOVERY_LOG_EVERY_AT_CAP  24u

bool zb_ota_discovery_should_log(unsigned attempt)
{
    if (attempt == 0) {
        return true;
    }
    if (zb_ota_discovery_retry_ms(attempt) < ZB_OTA_DISCOVERY_RETRY_CAP_MS) {
        return false;
    }
    /* The first attempt whose delay is the cap — a small constant (7), found
     * by walking up, so no attempt count can make this loop long. */
    unsigned first_at_cap = 0;
    while (zb_ota_discovery_retry_ms(first_at_cap) < ZB_OTA_DISCOVERY_RETRY_CAP_MS) {
        first_at_cap++;
    }
    return ((attempt - first_at_cap) % ZB_OTA_DISCOVERY_LOG_EVERY_AT_CAP) == 0;
}

const char *zb_ota_verdict_name(zb_ota_verdict_t verdict)
{
    switch (verdict) {
    case ZB_OTA_ACCEPT:               return "accept";
    case ZB_OTA_REJECT_MANUFACTURER:  return "wrong-manufacturer";
    case ZB_OTA_REJECT_IMAGE_TYPE:    return "wrong-image-type";
    case ZB_OTA_REJECT_DOWNGRADE:     return "downgrade-refused";
    default:                          return "unknown";
    }
}
