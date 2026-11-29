// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared Wi-Fi Station Policy (Implementation)
 *
 * See lamp_wifi.h for why this exists (BUG-204).
 */

#include "lamp_wifi.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* Apply the fields that make up the policy. Split out so the from-scratch and
 * re-assert entry points cannot drift apart — which is the failure this whole
 * file is here to prevent. */
static void apply_sta_policy(wifi_config_t *cfg)
{
    /* --- Security posture (WPA3-Personal capable) --- */
    /* Accept any authmode the AP offers; the driver still negotiates the
     * strongest mutually supported one. A non-OPEN threshold here would
     * refuse open and WEP networks outright. */
    cfg->sta.threshold.authmode = WIFI_AUTH_OPEN;
    cfg->sta.pmf_cfg.capable    = true;
    cfg->sta.pmf_cfg.required   = false;
    cfg->sta.sae_pwe_h2e        = WPA3_SAE_PWE_BOTH;

    /* --- AP selection (BUG-204) --- */
    /* Scan every channel and take the strongest match. Both fields are
     * required: sort_method only orders the scan list, and WIFI_FAST_SCAN
     * stops the scan at the first match, so the list it would sort has a
     * single entry. */
    cfg->sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg->sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
}

static void copy_field(uint8_t *dst, size_t width, const char *src)
{
    if (src != NULL) {
        size_t n = strlen(src);
        memcpy(dst, src, n < width ? n : width);
    }
}

void lamp_wifi_sta_config(wifi_config_t *cfg, const char *ssid, const char *pass)
{
    if (cfg == NULL) {
        return;
    }

    /* Zero first: designated initializers leave padding and unnamed fields as
     * stack garbage, and the driver reads the whole struct. */
    memset(cfg, 0, sizeof(*cfg));
    apply_sta_policy(cfg);

    /* The driver reads both fields as fixed-width, NUL-terminated only when
     * shorter: a 32-byte SSID and a 64-character password (a hex PSK) fill
     * them exactly. Terminating them, as this once did, cut the last byte
     * off each (BUG-455). The memset above supplies the terminator for
     * anything shorter. */
    copy_field(cfg->sta.ssid, sizeof(cfg->sta.ssid), ssid);
    copy_field(cfg->sta.password, sizeof(cfg->sta.password), pass);
}

void lamp_wifi_sta_reassert(wifi_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }

    apply_sta_policy(cfg);

    /* Drop the driver's cached AP pin so the next scan is free to pick a
     * different, closer node. */
    cfg->sta.bssid_set = false;
    memset(cfg->sta.bssid, 0, sizeof(cfg->sta.bssid));
    cfg->sta.channel = 0;
}

/* Index of the weakest row in out[0..count), or -1 when count is 0. */
static int weakest_row(const lamp_wifi_network_t *out, uint16_t count)
{
    int idx = -1;
    for (uint16_t i = 0; i < count; i++) {
        if (idx < 0 || out[i].rssi < out[idx].rssi) {
            idx = (int)i;
        }
    }
    return idx;
}

uint16_t lamp_wifi_collapse_scan(const wifi_ap_record_t *records, uint16_t n_records,
                                 lamp_wifi_network_t *out, uint16_t max_out)
{
    if (out == NULL || max_out == 0 || records == NULL) {
        return 0;
    }

    uint16_t count = 0;

    for (uint16_t i = 0; i < n_records; i++) {
        const char *ssid = (const char *)records[i].ssid;
        if (ssid[0] == '\0') {
            continue;  /* hidden network — nothing to show */
        }

        /* Same SSID already listed? Keep the stronger reading. */
        bool merged = false;
        for (uint16_t j = 0; j < count; j++) {
            if (strncmp(out[j].ssid, ssid, sizeof(out[j].ssid) - 1) == 0) {
                if (records[i].rssi > out[j].rssi) {
                    out[j].rssi = records[i].rssi;
                }
                merged = true;
                break;
            }
        }
        if (merged) {
            continue;
        }

        /* New SSID. Append, or — when full — displace the weakest row only if
         * this one is stronger, so a bounded list keeps its strongest entries. */
        int slot;
        if (count < max_out) {
            slot = count++;
        } else {
            slot = weakest_row(out, count);
            if (slot < 0 || records[i].rssi <= out[slot].rssi) {
                continue;
            }
        }
        snprintf(out[slot].ssid, sizeof(out[slot].ssid), "%s", ssid);
        out[slot].rssi = records[i].rssi;
    }

    /* Strongest first. Insertion sort: the list is a few dozen rows at most,
     * and stability keeps the driver's own ordering for equal readings. */
    for (uint16_t i = 1; i < count; i++) {
        lamp_wifi_network_t key = out[i];
        int j = (int)i - 1;
        while (j >= 0 && out[j].rssi < key.rssi) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = key;
    }

    return count;
}

/* BUG-191 */
bool lamp_wifi_cred_quoted(const char *s)
{
    if (s == NULL) {
        return false;
    }
    size_t n = strlen(s);
    if (n < 2) {
        return false;
    }
    char first = s[0], last = s[n - 1];
    return (first == '"' || first == '\'') && first == last;
}

/* BUG-455 */
const char *lamp_wifi_cred_too_long(const char *ssid, const char *pass)
{
    if (ssid != NULL && strlen(ssid) > 32) {
        return "SSID too long (32 bytes max)";
    }
    if (pass != NULL && strlen(pass) > 64) {
        return "Password too long (64 characters max)";
    }
    return NULL;
}
