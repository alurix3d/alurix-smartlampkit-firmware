// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — ESPHome OTA response-code names (BUG-350)
 *
 * ESPHome's OTAErrorTrigger is Trigger<uint8_t>: the `on_error` lambda gets
 * the failing OTAResponseTypes code as `x`. Until BUG-350 both transports'
 * lambdas discarded it and wrote the same constant line for every cause —
 * and that line is the only artefact of a failed ESPHome update that
 * survives the reboot.
 *
 * The table mirrors `enum OTAResponseTypes` in ESPHome's
 * components/ota/ota_backend.h (2026.8.2; the bench's 2026.4.4 is a strict
 * subset). Plain C so firmware/tests/host/test_esphome_ota_err_name.c
 * compiles it unchanged. A code this table does not know reports as
 * "UNKNOWN" — the hex value printed beside it is what can be looked up.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline const char *lamp_esphome_ota_err_name(uint8_t code)
{
    switch (code) {
    case 0x00: return "OK";
    case 0x80: return "MAGIC";
    case 0x81: return "UPDATE_PREPARE";
    case 0x82: return "AUTH_INVALID";
    case 0x83: return "WRITING_FLASH";
    case 0x84: return "UPDATE_END";
    case 0x85: return "INVALID_BOOTSTRAPPING";
    case 0x86: return "WRONG_CURRENT_FLASH_CONFIG";
    case 0x87: return "WRONG_NEW_FLASH_CONFIG";
    case 0x88: return "ESP8266_NOT_ENOUGH_SPACE";
    case 0x89: return "ESP32_NOT_ENOUGH_SPACE";
    case 0x8A: return "NO_UPDATE_PARTITION";
    case 0x8B: return "MD5_MISMATCH";
    case 0x8C: return "RP2040_NOT_ENOUGH_SPACE";
    case 0x8D: return "SIGNATURE_INVALID";
    case 0x8E: return "UNSUPPORTED_OTA_TYPE";
    case 0x8F: return "PARTITION_TABLE_VERIFY";
    case 0x90: return "PARTITION_TABLE_UPDATE";
    case 0x91: return "BOOTLOADER_VERIFY";
    case 0x92: return "BOOTLOADER_UPDATE";
    case 0x93: return "VERSION_DOWNGRADE";
    /* http_request OTA platform's own codes (ota_http_request.h):
     * OTA_MD5_INVALID / OTA_BAD_URL / OTA_CONNECTION_ERROR. */
    case 0x10: return "MD5_INVALID";
    case 0x11: return "BAD_URL";
    case 0x12: return "CONNECTION_ERROR";
    case 0xFF: return "UNKNOWN_ERROR";
    default:   return "UNKNOWN";
    }
}

#ifdef __cplusplus
}
#endif
