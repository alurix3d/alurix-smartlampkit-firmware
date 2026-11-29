// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal: a Zigbee lamp keeps no Wi-Fi
 * credentials (BUG-454, BUG-458)
 */

#pragma once

#include <stdbool.h>

/**
 * When protocol is "zigbee", erase NVS_NS_WIFI_CREDS (SSID, password, RSSI,
 * static IP) and, if present, ESP-IDF's Wi-Fi driver namespace ("nvs.net80211",
 * written when a Wi-Fi runtime previously ran without a factory reset), then
 * return true; for any other protocol touch nothing and return false.
 * custom-wifi writes the namespace too, but every move to Zigbee goes through
 * the portal, so this is the one place a lamp settling on Zigbee sheds the
 * password typed during setup.
 *
 * True means "store no credentials", even if NVS would not open.
 *
 * Host-tested in firmware/tests/host/test_portal_wifi_creds.c.
 */
bool portal_wifi_creds_forget(const char *protocol);
