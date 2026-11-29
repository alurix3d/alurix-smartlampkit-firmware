// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — flash_used_bytes for GET /api/info (BUG-480)
 */

#ifndef API_FLASH_USED_H
#define API_FLASH_USED_H

#include <stdint.h>
#include "esp_partition.h"

/**
 * The running image's length in bytes, verified once and then cached for the
 * life of the boot. Falls back to the partition size if the image will not
 * verify, as the route always has.
 *
 * Not thread-safe by itself: its one caller runs under the API mutex. Only
 * api_core_invoke's no-mutex fallback could race it, which the shipped boot
 * cannot reach (api_core_init comes first); the worst case there is a repeated
 * verify storing the same length.
 */
uint32_t api_flash_used_bytes(const esp_partition_t *running);

#endif /* API_FLASH_USED_H */
