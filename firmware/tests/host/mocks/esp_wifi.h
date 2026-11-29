// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock esp_wifi.h for host unit tests.
 *
 * lamp_wifi.c and portal_wifi_connect.c only need the types and driver error
 * codes; the driver entry points live in the firmwares, not in shared helpers.
 */
#pragma once

#include "esp_err.h"
#include "esp_wifi_types.h"

#define ESP_ERR_WIFI_BASE       0x3000
#define ESP_ERR_WIFI_STATE      (ESP_ERR_WIFI_BASE + 6)
#define ESP_ERR_WIFI_CONN       (ESP_ERR_WIFI_BASE + 7)
