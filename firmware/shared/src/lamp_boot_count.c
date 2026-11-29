// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot counter (BUG-27). See lamp_boot_count.h.
 * Host-tested in firmware/tests/host/test_boot_count.c against an in-memory
 * NVS: the on-device half is just nvs.h.
 */

#include "lamp_boot_count.h"
#include "lamp_nvs.h"

#include "nvs.h"

uint32_t lamp_boot_count_increment(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h) != ESP_OK) {
        return 0;
    }
    uint32_t count = 0;
    /* NOT_FOUND on a fresh device is the expected first read: count stays 0. */
    (void)nvs_get_u32(h, NVS_KEY_BOOT_COUNT, &count);
    count++;
    if (nvs_set_u32(h, NVS_KEY_BOOT_COUNT, count) != ESP_OK ||
        nvs_commit(h) != ESP_OK) {
        nvs_close(h);
        return 0;
    }
    nvs_close(h);
    return count;
}

uint32_t lamp_boot_count_get(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &h) != ESP_OK) {
        return 0;
    }
    uint32_t count = 0;
    if (nvs_get_u32(h, NVS_KEY_BOOT_COUNT, &count) != ESP_OK) {
        count = 0;
    }
    nvs_close(h);
    return count;
}
