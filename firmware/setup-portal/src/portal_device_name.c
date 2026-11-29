// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal: the stored device name (SP-05)
 *
 * The page never sends dev_name, so writing a default whenever it was absent
 * overwrote the name a lamp already had each time it was set up again (a
 * router change, say), and the download-verified callback wrote "Smart Lamp"
 * over it. Both now come here: keep an existing name, and write the
 * MAC-derived default only when there is none.
 */

#include "portal_device_name.h"
#include "lamp_device_name.h"
#include "lamp_nvs.h"

#include <stdint.h>
#include "esp_mac.h"

void portal_ensure_device_name(nvs_handle_t cfg_h, const char *requested_name)
{
    if (requested_name != NULL && requested_name[0] != '\0') {
        nvs_set_str(cfg_h, NVS_KEY_DEVICE_NAME, requested_name);
        return;
    }
    char existing[33] = {0};
    size_t existing_len = sizeof(existing);
    if (nvs_get_str(cfg_h, NVS_KEY_DEVICE_NAME, existing, &existing_len) == ESP_OK &&
        existing[0] != '\0') {
        return;
    }
    char default_name[33];
    uint8_t sta_mac[6];
    esp_read_mac(sta_mac, ESP_MAC_WIFI_STA);
    lamp_format_default_device_name(default_name, sizeof(default_name), sta_mac);
    nvs_set_str(cfg_h, NVS_KEY_DEVICE_NAME, default_name);
}
