// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock esp_wifi_types.h for host unit tests.
 *
 * Models just enough of the ESP-IDF station config for lamp_wifi.c to compile
 * and be asserted against on the host.
 *
 * DELIBERATELY NOT LAYOUT-FAITHFUL. The real wifi_config_t is a union with many
 * more fields; this carries only the ones the shared policy sets, in no
 * particular order. Tests written against it must assert *intent* ("scan_method
 * is WIFI_ALL_CHANNEL_SCAN"), never sizeof or field offsets — those would pass
 * here and tell you nothing about the firmware.
 *
 * The enum values below do matter and are taken from ESP-IDF
 * (esp_wifi_types_generic.h): WIFI_FAST_SCAN is 0, so a zeroed config selects
 * fast scan. That is the default BUG-204 was about, and a test that pins it
 * needs the numbering to be right.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    WIFI_FAST_SCAN = 0,          /* scan ends at the first SSID match */
    WIFI_ALL_CHANNEL_SCAN,       /* scan all channels, then choose */
} wifi_scan_method_t;

typedef enum {
    WIFI_CONNECT_AP_BY_SIGNAL = 0,
    WIFI_CONNECT_AP_BY_SECURITY,
} wifi_sort_method_t;

typedef enum {
    WIFI_AUTH_OPEN = 0,
    WIFI_AUTH_WEP,
    WIFI_AUTH_WPA_PSK,
    WIFI_AUTH_WPA2_PSK,
    WIFI_AUTH_WPA_WPA2_PSK,
    WIFI_AUTH_ENTERPRISE,
    WIFI_AUTH_WPA3_PSK,
    WIFI_AUTH_WPA2_WPA3_PSK,
} wifi_auth_mode_t;

typedef enum {
    WPA3_SAE_PWE_UNSPECIFIED = 0,
    WPA3_SAE_PWE_HUNT_AND_PECK,
    WPA3_SAE_PWE_HASH_TO_ELEMENT,
    WPA3_SAE_PWE_BOTH,
} wifi_sae_pwe_method_t;

typedef struct {
    wifi_auth_mode_t authmode;
    int8_t           rssi;
} wifi_scan_threshold_t;

typedef struct {
    bool capable;
    bool required;
} wifi_pmf_config_t;

typedef struct {
    uint8_t               ssid[32];
    uint8_t               password[64];
    wifi_scan_method_t    scan_method;
    bool                  bssid_set;
    uint8_t               bssid[6];
    uint8_t               channel;
    wifi_sort_method_t    sort_method;
    wifi_scan_threshold_t threshold;
    wifi_pmf_config_t     pmf_cfg;
    wifi_sae_pwe_method_t sae_pwe_h2e;
} wifi_sta_config_t;

/* The AP half of the union. lamp_wifi.c never touches it, but wifi_manager.c
 * does, and test_wifi_reconnect.c compiles that file in — so the union has to
 * carry both arms or the sizes disagree. */
typedef struct {
    uint8_t          ssid[32];
    uint8_t          ssid_len;
    uint8_t          password[64];
    uint8_t          channel;
    int              max_connection;
    wifi_auth_mode_t authmode;
} wifi_ap_config_t;

typedef union {
    wifi_sta_config_t sta;
    wifi_ap_config_t  ap;
} wifi_config_t;

/* One raw scan record, as returned by esp_wifi_scan_get_ap_records(). Only
 * the fields lamp_wifi_collapse_scan() reads; the real struct carries far more
 * (bssid, channel, authmode, PHY flags). Same intent-not-layout caveat. */
typedef struct {
    uint8_t ssid[33];
    int8_t  rssi;
} wifi_ap_record_t;

/* Disconnect reason codes used by the firmwares' event handlers. */
#define WIFI_REASON_NO_AP_FOUND            201
#define WIFI_REASON_AUTH_EXPIRE              2
#define WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT  15
#define WIFI_REASON_MIC_FAILURE             14
#define WIFI_REASON_HANDSHAKE_TIMEOUT      204
