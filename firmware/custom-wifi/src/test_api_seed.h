// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Custom Wi-Fi Firmware
 * test_api_seed.h — TEST-API build: provision the device from the compiled-in
 * debug Wi-Fi credentials (BUG-301)
 *
 * Called from app_main() only under CONFIG_SMARTLAMP_TEST_API, after the NVS
 * migration and BEFORE main.c reads dev_config/provisioned to pick the boot
 * branch. Production builds never call it.
 *
 * The seed stands in for the setup portal, so it leaves the portal's
 * footprint: Wi-Fi credentials in wifi_creds, then dev_config/provisioned=1
 * (credentials first, the order the portal uses). It also marks a device
 * provisioned whose credentials are already present but whose flag is not:
 * the portal's POST /api/wifi/connect saves credentials and leaves the flag
 * to the download step, so a bench board that last ran a portal suite comes
 * to this build with credentials and no flag. Before, the seed ran only when
 * the credentials were missing, and only from wifi_manager_init(), which runs
 * after the boot-branch read; such a board took the unprovisioned TEST-API
 * branch on every boot (CW-53, HIL run 40462746622).
 *
 * first_conn is not touched: the portal sets it only after a validated
 * connection, and the celebration-wipe suite drives it itself.
 *
 * Header-only so the host test can compile it against an in-memory NVS.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "esp_log.h"
#include "nvs.h"
#include "lamp_nvs.h"

/**
 * Seed credentials if absent, then make sure the device is marked provisioned.
 *
 * @param debug_ssid  CONFIG_SMARTLAMP_DEBUG_WIFI_SSID ("" = nothing to seed)
 * @param debug_pass  CONFIG_SMARTLAMP_DEBUG_WIFI_PASS
 * @return true if Wi-Fi credentials are in NVS after the call (and
 *         provisioned=1 was written or already set).
 */
static inline bool test_api_seed_provisioning(const char *debug_ssid,
                                              const char *debug_pass)
{
    static const char *SEED_TAG = "test_api_seed";
    (void)SEED_TAG;   /* unused when the log level compiles ESP_LOGI out */
    bool have_creds = false;
    nvs_handle_t h;

    if (nvs_open(NVS_NS_WIFI_CREDS, NVS_READWRITE, &h) == ESP_OK) {
        char ssid[33] = {0};
        size_t len = sizeof(ssid);
        if (nvs_get_str(h, NVS_KEY_WIFI_SSID, ssid, &len) == ESP_OK
            && ssid[0] != '\0') {
            have_creds = true;
        } else if (debug_ssid && debug_ssid[0] != '\0') {
            /* §5: no SSID in any log, serial included. */
            ESP_LOGI(SEED_TAG, "TEST-API: no NVS credentials — seeding the debug Wi-Fi credentials");
            if (nvs_set_str(h, NVS_KEY_WIFI_SSID, debug_ssid) == ESP_OK
                && nvs_set_str(h, NVS_KEY_WIFI_PASS,
                               debug_pass ? debug_pass : "") == ESP_OK
                && nvs_commit(h) == ESP_OK) {
                have_creds = true;
            }
        }
        nvs_close(h);
    }
    if (!have_creds) {
        return false;
    }

    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h) == ESP_OK) {
        uint8_t provisioned = 0;
        nvs_get_u8(h, NVS_KEY_PROVISIONED, &provisioned);
        if (provisioned != 1) {
            ESP_LOGI(SEED_TAG, "TEST-API: credentials present — marking the device provisioned (BUG-301)");
            nvs_set_u8(h, NVS_KEY_PROVISIONED, 1);
            nvs_commit(h);
        }
        nvs_close(h);
    }
    return true;
}
