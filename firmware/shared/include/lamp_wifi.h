// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared Wi-Fi Station Policy
 *
 * One definition of how this product joins a Wi-Fi network, used by every
 * firmware that runs a station. Two things are bundled here deliberately,
 * because they are both "connection policy" and both had to be remembered at
 * four separate call sites before this existed:
 *
 *   1. Security posture — PMF capable, SAE PWE auto-select. Required for the
 *      WPA3-Personal networks this product is expected to meet (§3, and the
 *      eero case that motivated it).
 *   2. AP selection — scan every channel and take the strongest match, rather
 *      than the first one found.
 *
 * BUG-204: point 2 is why this file exists. ESP-IDF's default is
 * WIFI_FAST_SCAN, whose documented behaviour is "scan will end after find SSID
 * match AP" — the first matching AP wins regardless of signal. Zeroing a
 * wifi_config_t selects it silently. On a mesh or multi-AP network the station
 * would latch onto whichever node the sweep reached first; at a weak enough
 * signal association still succeeds while DHCP does not, so the device ends up
 * associated with no lease and the portal reports "Could not connect to Wi-Fi
 * network" — blaming the user's credentials for an AP-selection bug.
 *
 * sort_method cannot fix that on its own: it orders the scan list, and under
 * WIFI_FAST_SCAN the list has one entry because the scan stopped at the first
 * match. Both fields have to be set together, which is exactly the kind of
 * pairing that does not survive being copied by hand.
 */

#pragma once

#include <stdbool.h>
#include "esp_wifi.h"
#include "esp_wifi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Populate a station config from scratch: zero it, apply this product's
 * connection policy, and copy in the credentials.
 *
 * Replaces the memset-then-set-four-fields block that every call site used to
 * carry. Callers pass the result straight to esp_wifi_set_config().
 *
 * Credentials are truncated to the driver's field widths (31 chars of SSID,
 * 63 of password, each NUL-terminated), matching the strlcpy behaviour every
 * call site had before this.
 *
 * @param cfg   Config to populate. Fully overwritten; must not be NULL.
 * @param ssid  Network SSID. NULL is treated as empty.
 * @param pass  Network password. NULL is treated as empty (open network).
 */
void lamp_wifi_sta_config(wifi_config_t *cfg, const char *ssid, const char *pass);

/**
 * Re-apply the connection policy to a config fetched from the driver, without
 * touching its credentials.
 *
 * For recovery paths that call esp_wifi_get_config() and want to correct the
 * driver's cached state. Also clears the BSSID and channel pin: the driver
 * caches the last AP it used, and a pinned BSSID makes every scan target one
 * specific node — so if that node goes away, the station reports NO_AP_FOUND
 * while the SSID is plainly on air, and a pinned *weak* node is BUG-204 made
 * persistent across reboots.
 *
 * @param cfg  Config to update in place; must not be NULL. Credentials kept.
 */
void lamp_wifi_sta_reassert(wifi_config_t *cfg);

/* =========================================================================
 * Credential validation
 * ========================================================================= */

/**
 * True when a credential is wrapped in a matched pair of quote characters —
 * `"MyNetwork"` or `'MyNetwork'` — which is a configuration artifact far more
 * often than a real SSID or password (BUG-191).
 *
 * The trigger in practice is shell-style quoting: `.env` files store
 * TEST_WIFI_SSID="MyNetwork", and any consumer that does not strip the quotes
 * (a grep|cut, a misquoted CI secret) hands them to /api/provision verbatim.
 * The firmware then scans forever for an SSID that does not exist (reason
 * 201, NO_AP_FOUND) with no recovery. Both firmwares that accept credentials
 * reject such a value with a 400 naming the problem rather than stripping it
 * silently — a genuinely quoted SSID is possible, and its owner deserves a
 * message rather than a silent mismatch.
 *
 * @param s  The credential; NULL and strings shorter than 2 are not quoted.
 */
bool lamp_wifi_cred_quoted(const char *s);

/**
 * The 400 message for a credential longer than a station can hold, or NULL
 * when both fit (BUG-455): an SSID over 32 bytes (802.11's limit, counted in
 * bytes because an SSID is bytes) or a password over 64 characters (a WPA
 * passphrase is at most 63 ASCII characters, a raw PSK 64 hex digits).
 *
 * Without this, both firmwares stored an overlong value and the driver's
 * fixed-width fields cut it short, so the lamp joined with a credential the
 * user never typed and failed with no clue why. There is deliberately no
 * lower bound: 5- and 13-character WEP keys are valid, and an open network
 * has no password at all.
 *
 * @param ssid  The SSID, or NULL
 * @param pass  The password, or NULL (absent)
 */
const char *lamp_wifi_cred_too_long(const char *ssid, const char *pass);

/* =========================================================================
 * Scan results → the list a user picks from
 * ========================================================================= */

/** One row of a user-facing network list. */
typedef struct {
    char   ssid[33];   /* NUL-terminated, ≤32 chars (802.11 SSID limit) */
    int8_t rssi;       /* strongest reading seen for this SSID, dBm */
} lamp_wifi_network_t;

/**
 * Collapse raw scan records into the list shown to a user: one row per SSID,
 * carrying that SSID's strongest reading, strongest first, hidden (empty-SSID)
 * entries dropped.
 *
 * Why this is policy and not a UI detail: a multi-AP or mesh network answers a
 * scan once per node, so the raw list carries the same SSID several times —
 * and the far node's row lands near the bottom. A user who scrolls past a
 * strong row and finds their own network again at -9x dBm reasonably concludes
 * the lamp cannot see it properly. Since the station connects by strongest
 * signal (lamp_wifi_sta_config), the strongest reading is also the honest
 * number to show. Both firmwares that present a scan list go through here so
 * they cannot drift apart.
 *
 * Bounded output: when there are more distinct SSIDs than max_out, the
 * strongest max_out are kept.
 *
 * @param records    Raw driver records (esp_wifi_scan_get_ap_records). May be
 *                   NULL when n_records is 0.
 * @param n_records  Number of raw records.
 * @param out        Destination rows; must hold max_out entries.
 * @param max_out    Capacity of out.
 * @return           Number of rows written to out (≤ max_out).
 */
uint16_t lamp_wifi_collapse_scan(const wifi_ap_record_t *records, uint16_t n_records,
                                 lamp_wifi_network_t *out, uint16_t max_out);

#ifdef __cplusplus
}
#endif
