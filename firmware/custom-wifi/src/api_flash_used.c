// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — flash_used_bytes for GET /api/info (BUG-480)
 *
 * esp_image_verify(ESP_IMAGE_VERIFY) hashes the whole image: about 610 ms on
 * the bench. Run per request, inside the API mutex HTTP and USB share, it held
 * up every other command, and control.html polls this route every 3 s.
 *
 * The figure cannot change while the image runs. OTA only ever writes the
 * inactive slot (esp_ota_begin refuses the running partition), and a new image
 * runs only after a restart, which also clears this cache.
 *
 * So verify on first use, not at boot, where it would delay Wi-Fi by the same
 * 610 ms for a figure most boots are never asked for.
 *
 * A failed verify is retried on later requests rather than cached at once: one
 * transient failure must not report the partition size until the next reboot.
 * The retries are capped, or an image that never verifies would bring the
 * per-request cost back.
 */

#include "api_flash_used.h"
#include "esp_image_format.h"

#include <stdbool.h>

#define VERIFY_MAX_ATTEMPTS 3

static uint32_t s_image_len;
static bool s_verified;
static int s_attempts;

uint32_t api_flash_used_bytes(const esp_partition_t *running)
{
    if (s_verified) {
        return s_image_len;
    }
    if (s_attempts < VERIFY_MAX_ATTEMPTS) {
        s_attempts++;
        esp_image_metadata_t img_data;
        const esp_partition_pos_t pos = {
            .offset = running->address,
            .size = running->size,
        };
        if (esp_image_verify(ESP_IMAGE_VERIFY, &pos, &img_data) == ESP_OK) {
            s_image_len = img_data.image_len;
            s_verified = true;
            return s_image_len;
        }
    }
    return running->size;
}
