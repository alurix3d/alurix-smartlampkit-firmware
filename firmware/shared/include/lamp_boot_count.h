// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot counter (BUG-27)
 *
 * One monotonically increasing u32 under NVS_KEY_BOOT_COUNT in
 * NVS_NS_DEVICE_CONFIG, shared by every firmware, incremented once per boot.
 * Zigbee kept its own inline copy of this since the first bring-up; the
 * other three firmwares never counted. Diagnostics (event log, serial dump,
 * bench triage) want one number that means the same thing on every image —
 * "how many times has this board booted, ever" — and this is it.
 *
 * Not reset by a protocol switch or an OTA (the key is in the shared config
 * namespace, which survives both); only a factory reset (NVS erase) clears it.
 * Wraps at 2^32 — a lamp rebooting every second would take 136 years.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Increment and persist the boot counter. Call once, early in app_main,
 * after NVS is initialised.
 *
 * @return the new count (1 on a fresh device), or 0 if NVS could not be
 *         opened or written — never a stale or half-written value.
 */
uint32_t lamp_boot_count_increment(void);

/** The persisted count without changing it; 0 when unset or unreadable. */
uint32_t lamp_boot_count_get(void);

#ifdef __cplusplus
}
#endif
