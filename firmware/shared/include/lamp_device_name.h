// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Default Device Name
 *
 * Single source of truth for the factory-default friendly device name:
 * "Alurix Smart Lamp Kit XXXX" (last two station-MAC bytes, upper-case hex).
 *
 * Used by setup-portal when provisioning without an explicit name, and by
 * custom-wifi as the /api/config fallback when NVS holds no name. Pure
 * formatting only — callers supply the MAC so the function stays
 * host-testable.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Longest string the formatter produces, including the NUL terminator. */
#define LAMP_DEVICE_NAME_MAX 27  /* "Alurix Smart Lamp Kit ABCD" + NUL */

/**
 * @brief Format the factory-default device name for a given station MAC.
 *
 * Writes at most @p len bytes including the NUL terminator; output is always
 * NUL-terminated when len > 0. A zero-length buffer is left untouched.
 *
 * @param buf  Destination buffer.
 * @param len  Destination buffer size in bytes.
 * @param mac  6-byte station MAC address.
 */
void lamp_format_default_device_name(char *buf, size_t len, const uint8_t mac[6]);

#ifdef __cplusplus
}
#endif
