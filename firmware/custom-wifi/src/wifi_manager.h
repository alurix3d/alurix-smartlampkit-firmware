// SPDX-License-Identifier: GPL-3.0-only
#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "esp_wifi_types.h"
#include "lamp_wifi.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_SCANNED_APS 15

typedef enum {
    WIFI_MODE_UNPROVISIONED,  /* AP Mode setup wizard */
    WIFI_MODE_PROVISIONED,    /* STA Mode connecting to home network */
} wifi_manager_mode_t;

/* One row of the scan list: the shared, collapsed shape (one row per SSID at
 * its strongest reading — see lamp_wifi_collapse_scan). */
typedef lamp_wifi_network_t wifi_scanned_network_t;

/**
 * @brief Initialize the Wi-Fi subsystem. 
 * Checks NVS for credentials to determine if we boot into AP or STA mode.
 */
esp_err_t wifi_manager_init(void);

/**
 * @brief Return true if the device booted with Wi-Fi credentials (STA mode),
 *        false if running in unprovisioned setup AP mode (CW-04).
 */
bool wifi_manager_is_provisioned(void);

/**
 * @brief Performs a blocking scan for available Wi-Fi networks.
 * @param out_networks Array to populate with results
 * @param max_networks Maximum number of networks to return
 * @param out_count Actual number of networks found
 */
esp_err_t wifi_manager_scan(wifi_scanned_network_t *out_networks, uint16_t max_networks, uint16_t *out_count);

/**
 * @brief Save credentials and trigger reboot to connect.
 */
esp_err_t wifi_manager_save_and_reboot(const char *ssid, const char *password);

/**
 * @brief Callback type for first-successful-connection event.
 * Called from the IP event handler when first_connect flag is set.
 */
typedef void (*wifi_manager_first_connect_cb_t)(void *led_strip, uint16_t num_leds);

/**
 * @brief Register a callback to be invoked on first successful Wi-Fi
 * connection after provisioning. Must be called before wifi_manager_init().
 */
void wifi_manager_set_on_first_connect(wifi_manager_first_connect_cb_t cb,
                                       void *led_strip, uint16_t num_leds);


#ifdef __cplusplus
}
#endif

#endif // WIFI_MANAGER_H
