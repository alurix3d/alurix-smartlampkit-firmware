// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal: a Zigbee lamp keeps no Wi-Fi
 * credentials (BUG-454, BUG-458)
 *
 * Zigbee never touches Wi-Fi after setup, but two copies can survive in NVS:
 *   - NVS_NS_WIFI_CREDS ("wifi_creds"): SSID/password typed in the portal.
 *   - "nvs.net80211": the ESP-IDF Wi-Fi driver's own persisted copy written
 *     when custom-wifi or esphome ran previously and the lamp fell back to
 *     the portal without a factory reset (BUG-458).
 *
 * Both places the portal settles on Zigbee come here: /api/provision, and the
 * verified download of a Zigbee image, which never calls /api/provision.
 */

#include "portal_wifi_creds.h"
#include "lamp_nvs.h"

#include <string.h>
#include "nvs.h"

/* ESP-IDF's Wi-Fi driver (libnet80211.a) stores STA credentials under this
 * namespace in the default NVS partition when CONFIG_ESP_WIFI_NVS_ENABLED=y.
 * It is IDF-internal rather than an Alurix schema namespace, so it stays local
 * here instead of lamp_nvs.h (BUG-458). */
#define WIFI_DRIVER_NVS_NS "nvs.net80211"

static void erase_namespace_if_present(const char *ns)
{
    nvs_handle_t h;
    /* Probe read-only first so a factory-fresh board without nvs.net80211
     * does not materialize an empty namespace entry in flash. */
    if (nvs_open(ns, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    nvs_close(h);
    if (nvs_open(ns, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool portal_wifi_creds_forget(const char *protocol)
{
    if (protocol == NULL || strcmp(protocol, "zigbee") != 0) {
        return false;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS_WIFI_CREDS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    erase_namespace_if_present(WIFI_DRIVER_NVS_NS);
    return true;
}
