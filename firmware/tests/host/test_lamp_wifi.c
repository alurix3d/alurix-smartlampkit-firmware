// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared Wi-Fi Station Policy Tests (Unity)
 *
 * BUG-204: every STA config in the C firmwares zeroed wifi_config_t and set
 * only PMF/SAE. Zero means WIFI_FAST_SCAN — "scan will end after find SSID
 * match AP" — so the station took the first matching AP rather than the
 * strongest. On a multi-AP network that meant associating with a distant node,
 * where association succeeds but DHCP does not, and the portal reported
 * "Could not connect to Wi-Fi network".
 *
 * These tests pin the policy that lamp_wifi_sta_config() applies. They assert
 * intent, never layout — the host mock of wifi_config_t is not layout-faithful
 * (see mocks/esp_wifi_types.h), so a sizeof or offset assertion here would pass
 * while telling you nothing about the firmware.
 *
 * Run via: cd firmware/tests/host/build && ctest
 */

#include <stdio.h>
#include <string.h>

#include "unity.h"
#include "lamp_wifi.h"

void setUp(void) {}
void tearDown(void) {}

/* =========================================================================
 * The BUG-204 regression itself
 * ========================================================================= */

void test_sta_config_scans_all_channels(void)
{
    /* The whole point: never leave scan_method at its zero value. */
    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, "net", "pw");
    TEST_ASSERT_EQUAL_INT(WIFI_ALL_CHANNEL_SCAN, cfg.sta.scan_method);
    TEST_ASSERT_NOT_EQUAL_INT(WIFI_FAST_SCAN, cfg.sta.scan_method);
}

void test_sta_config_sorts_by_signal(void)
{
    /* Required alongside all-channel scanning: under fast scan the list this
     * sorts has one entry, so sort_method alone would be inert.
     *
     * HONEST LIMITATION: WIFI_CONNECT_AP_BY_SIGNAL is 0, so a zeroed config
     * satisfies this assertion too — verified by reverting the fix, where
     * scans_all_channels fails and this does not. It documents intent and
     * guards against someone setting BY_SECURITY; it is not the regression
     * guard. scan_method is the load-bearing field. */
    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, "net", "pw");
    TEST_ASSERT_EQUAL_INT(WIFI_CONNECT_AP_BY_SIGNAL, cfg.sta.sort_method);
}

void test_zeroed_config_would_have_been_fast_scan(void)
{
    /* Pins the ESP-IDF default that made this a silent bug: a memset config
     * selects fast scan without anyone writing "fast scan" anywhere. If this
     * ever fails, the enum numbering changed and the rationale needs revisiting. */
    wifi_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    TEST_ASSERT_EQUAL_INT(WIFI_FAST_SCAN, cfg.sta.scan_method);
}

/* =========================================================================
 * Security posture — carried over from the old check_wifi_pmf.py rule
 * ========================================================================= */

void test_sta_config_sets_pmf_capable_not_required(void)
{
    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, "net", "pw");
    TEST_ASSERT_TRUE(cfg.sta.pmf_cfg.capable);
    /* required=true would refuse APs that do not offer PMF. */
    TEST_ASSERT_FALSE(cfg.sta.pmf_cfg.required);
}

void test_sta_config_sets_sae_pwe_both(void)
{
    /* WPA3-Personal: let the driver pick H2E or hunt-and-peck per AP. */
    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, "net", "pw");
    TEST_ASSERT_EQUAL_INT(WPA3_SAE_PWE_BOTH, cfg.sta.sae_pwe_h2e);
}

void test_sta_config_authmode_threshold_is_open(void)
{
    /* A stricter threshold would refuse open networks outright; the driver
     * still negotiates the strongest mode the AP actually offers. */
    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, "net", "pw");
    TEST_ASSERT_EQUAL_INT(WIFI_AUTH_OPEN, cfg.sta.threshold.authmode);
}

/* =========================================================================
 * Credentials
 * ========================================================================= */

void test_sta_config_copies_credentials(void)
{
    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, "example-net", "hunter2");
    TEST_ASSERT_EQUAL_STRING("example-net", (const char *)cfg.sta.ssid);
    TEST_ASSERT_EQUAL_STRING("hunter2", (const char *)cfg.sta.password);
}

void test_sta_config_null_credentials_are_empty_not_a_crash(void)
{
    /* An open network passes no password; the portal can also reach this with
     * a missing JSON field. */
    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, "open-net", NULL);
    TEST_ASSERT_EQUAL_STRING("open-net", (const char *)cfg.sta.ssid);
    TEST_ASSERT_EQUAL_STRING("", (const char *)cfg.sta.password);
}

void test_sta_config_overlong_credentials_are_truncated_to_the_field(void)
{
    /* Longer than the driver's fields: cut to the field width. The handlers
     * refuse such values before they get here (BUG-455). */
    char long_ssid[100];
    memset(long_ssid, 'a', sizeof(long_ssid));
    long_ssid[sizeof(long_ssid) - 1] = '\0';

    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, long_ssid, long_ssid);
    TEST_ASSERT_EQUAL_UINT(32, strnlen((const char *)cfg.sta.ssid, sizeof(cfg.sta.ssid)));
    TEST_ASSERT_EQUAL_UINT(64, strnlen((const char *)cfg.sta.password, sizeof(cfg.sta.password)));
}

void test_sta_config_keeps_a_full_length_ssid_and_password(void)
{
    /* BUG-455: 32 bytes is a legal SSID and 64 characters a legal password
     * (a hex PSK). The driver's fields hold exactly that many bytes with no
     * terminator; NUL-terminating dropped the last byte of each, so a
     * credential the handlers accept could never connect. */
    char ssid[33], pass[65];
    memset(ssid, 'S', 32); ssid[32] = '\0';
    memset(pass, 'f', 64); pass[64] = '\0';

    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, ssid, pass);
    TEST_ASSERT_EQUAL_MEMORY(ssid, cfg.sta.ssid, 32);
    TEST_ASSERT_EQUAL_MEMORY(pass, cfg.sta.password, 64);
}

void test_sta_config_clears_stale_fields(void)
{
    /* Building from scratch must not inherit a previous config's AP pin. */
    wifi_config_t cfg;
    memset(&cfg, 0xAB, sizeof(cfg));
    lamp_wifi_sta_config(&cfg, "net", "pw");
    TEST_ASSERT_FALSE(cfg.sta.bssid_set);
    TEST_ASSERT_EQUAL_UINT8(0, cfg.sta.channel);
}

/* =========================================================================
 * Re-assert path (driver recovery)
 * ========================================================================= */

void test_reassert_applies_policy_without_touching_credentials(void)
{
    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, "example-net", "hunter2");
    cfg.sta.scan_method = WIFI_FAST_SCAN;      /* simulate the driver's cache */
    cfg.sta.pmf_cfg.capable = false;

    lamp_wifi_sta_reassert(&cfg);

    TEST_ASSERT_EQUAL_INT(WIFI_ALL_CHANNEL_SCAN, cfg.sta.scan_method);
    TEST_ASSERT_TRUE(cfg.sta.pmf_cfg.capable);
    TEST_ASSERT_EQUAL_STRING("example-net", (const char *)cfg.sta.ssid);
    TEST_ASSERT_EQUAL_STRING("hunter2", (const char *)cfg.sta.password);
}

void test_reassert_clears_the_ap_pin(void)
{
    /* A pinned BSSID makes every scan target one node: if it vanishes the
     * station reports NO_AP_FOUND while the SSID is on air, and if it is merely
     * weak, BUG-204 persists across reboots. */
    wifi_config_t cfg;
    lamp_wifi_sta_config(&cfg, "net", "pw");
    cfg.sta.bssid_set = true;
    memset(cfg.sta.bssid, 0x11, sizeof(cfg.sta.bssid));
    cfg.sta.channel = 6;

    lamp_wifi_sta_reassert(&cfg);

    TEST_ASSERT_FALSE(cfg.sta.bssid_set);
    TEST_ASSERT_EQUAL_UINT8(0, cfg.sta.channel);
    for (size_t i = 0; i < sizeof(cfg.sta.bssid); i++) {
        TEST_ASSERT_EQUAL_UINT8(0, cfg.sta.bssid[i]);
    }
}

/* =========================================================================
 * Null safety — the portal calls these from request handlers
 * ========================================================================= */

void test_null_config_does_not_crash(void)
{
    lamp_wifi_sta_config(NULL, "net", "pw");
    lamp_wifi_sta_reassert(NULL);
    TEST_PASS();
}

/* =========================================================================
 * Scan-list collapse — the list a user picks from
 *
 * A mesh answers a scan once per node, so the raw list repeats the same SSID
 * and the far node's row sits at -9x dBm near the bottom. The user-facing list
 * must show each network once, at its strongest reading, strongest first.
 * ========================================================================= */

static wifi_ap_record_t rec(const char *ssid, int8_t rssi)
{
    wifi_ap_record_t r;
    memset(&r, 0, sizeof(r));
    snprintf((char *)r.ssid, sizeof(r.ssid), "%s", ssid);
    r.rssi = rssi;
    return r;
}

void test_collapse_merges_duplicate_ssids_keeping_strongest(void)
{
    /* Two nodes broadcasting one SSID (mesh/repeater), a guest variant, and
     * two unrelated networks. */
    wifi_ap_record_t in[] = {
        rec("cafe-lobby", -38), rec("example-net", -62), rec("example-net-guest", -63),
        rec("printer-2g", -66),  rec("example-net", -91),
    };
    lamp_wifi_network_t out[8];
    uint16_t n = lamp_wifi_collapse_scan(in, 5, out, 8);

    TEST_ASSERT_EQUAL_UINT16(4, n);
    for (uint16_t i = 0; i < n; i++) {
        if (strcmp(out[i].ssid, "example-net") == 0) {
            TEST_ASSERT_EQUAL_INT8(-62, out[i].rssi);
        }
    }
    /* No SSID appears twice. */
    for (uint16_t i = 0; i < n; i++)
        for (uint16_t j = i + 1; j < n; j++)
            TEST_ASSERT_NOT_EQUAL(0, strcmp(out[i].ssid, out[j].ssid));
}

void test_collapse_takes_strongest_even_when_weak_node_comes_first(void)
{
    /* Ordering of the raw records must not matter. */
    wifi_ap_record_t in[] = { rec("net", -94), rec("other", -70), rec("net", -55) };
    lamp_wifi_network_t out[4];
    uint16_t n = lamp_wifi_collapse_scan(in, 3, out, 4);
    TEST_ASSERT_EQUAL_UINT16(2, n);
    TEST_ASSERT_EQUAL_STRING("net", out[0].ssid);
    TEST_ASSERT_EQUAL_INT8(-55, out[0].rssi);
}

void test_collapse_sorts_strongest_first(void)
{
    wifi_ap_record_t in[] = { rec("c", -80), rec("a", -40), rec("b", -60) };
    lamp_wifi_network_t out[4];
    uint16_t n = lamp_wifi_collapse_scan(in, 3, out, 4);
    TEST_ASSERT_EQUAL_UINT16(3, n);
    TEST_ASSERT_EQUAL_STRING("a", out[0].ssid);
    TEST_ASSERT_EQUAL_STRING("b", out[1].ssid);
    TEST_ASSERT_EQUAL_STRING("c", out[2].ssid);
}

void test_collapse_drops_hidden_networks(void)
{
    wifi_ap_record_t in[] = { rec("", -30), rec("shown", -50), rec("", -40) };
    lamp_wifi_network_t out[4];
    uint16_t n = lamp_wifi_collapse_scan(in, 3, out, 4);
    TEST_ASSERT_EQUAL_UINT16(1, n);
    TEST_ASSERT_EQUAL_STRING("shown", out[0].ssid);
}

void test_collapse_bounded_output_keeps_the_strongest(void)
{
    /* custom-wifi caps its list (MAX_SCANNED_APS). A cap must drop the weakest
     * networks, never the strongest — and never a duplicate's stronger reading.
     * Records arrive weakest-first here so a naive "first N" would be wrong. */
    wifi_ap_record_t in[] = {
        rec("w1", -90), rec("w2", -85), rec("s1", -40), rec("s2", -45),
        rec("s1", -95),  /* duplicate of a kept SSID, weaker */
        rec("s3", -50),
    };
    lamp_wifi_network_t out[3];
    uint16_t n = lamp_wifi_collapse_scan(in, 6, out, 3);
    TEST_ASSERT_EQUAL_UINT16(3, n);
    TEST_ASSERT_EQUAL_STRING("s1", out[0].ssid);
    TEST_ASSERT_EQUAL_INT8(-40, out[0].rssi);
    TEST_ASSERT_EQUAL_STRING("s2", out[1].ssid);
    TEST_ASSERT_EQUAL_STRING("s3", out[2].ssid);
}

void test_collapse_empty_and_null_inputs(void)
{
    lamp_wifi_network_t out[2];
    TEST_ASSERT_EQUAL_UINT16(0, lamp_wifi_collapse_scan(NULL, 0, out, 2));
    wifi_ap_record_t in[] = { rec("x", -50) };
    TEST_ASSERT_EQUAL_UINT16(0, lamp_wifi_collapse_scan(in, 1, NULL, 2));
    TEST_ASSERT_EQUAL_UINT16(0, lamp_wifi_collapse_scan(in, 1, out, 0));
    TEST_ASSERT_EQUAL_UINT16(0, lamp_wifi_collapse_scan(in, 0, out, 2));
}

/* ------------------------------------------------------------------------
 * BUG-191 — quoted credentials
 * ------------------------------------------------------------------------ */

void test_cred_quoted_detects_a_matched_double_quote_pair(void)
{
    /* The exact bytes found in nvs.net80211 sta.ssid on the bricked board:
     * a 22 (") byte at each end of the name, length +2. */
    TEST_ASSERT_TRUE(lamp_wifi_cred_quoted("\"MyNetwork\""));
    TEST_ASSERT_TRUE(lamp_wifi_cred_quoted("\"\""));           /* two quotes, nothing inside */
    TEST_ASSERT_TRUE(lamp_wifi_cred_quoted("\"pass word\""));
}

void test_cred_quoted_detects_a_matched_single_quote_pair(void)
{
    /* Shell single quoting is just as common in .env files. */
    TEST_ASSERT_TRUE(lamp_wifi_cred_quoted("'MyNetwork'"));
}

void test_cred_quoted_ignores_unmatched_and_interior_quotes(void)
{
    /* A quote that is part of the name, not wrapping it, is legitimate. */
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted("Bob's Wi-Fi"));
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted("\"open quote"));
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted("close quote\""));
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted("\"mixed'"));
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted("'mixed\""));
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted("say \"hi\" now"));
}

/* ------------------------------------------------------------------------
 * BUG-455 — credentials longer than 802.11 allows
 * ------------------------------------------------------------------------ */

static void fill(char *buf, char c, size_t n)
{
    memset(buf, c, n);
    buf[n] = '\0';
}

void test_cred_too_long_refuses_a_33_byte_ssid(void)
{
    char ssid[40];
    fill(ssid, 's', 33);
    TEST_ASSERT_EQUAL_STRING("SSID too long (32 bytes max)",
                             lamp_wifi_cred_too_long(ssid, "password"));
}

void test_cred_too_long_counts_ssid_bytes_not_characters(void)
{
    /* "\xc3\xa9" (U+00E9) is two bytes: 17 of them are 34 bytes, over the
     * limit though only 17 characters. */
    char ssid[64] = "";
    for (int i = 0; i < 17; i++) strcat(ssid, "\xc3\xa9");
    TEST_ASSERT_NOT_NULL(lamp_wifi_cred_too_long(ssid, NULL));
    ssid[32] = '\0';   /* 16 characters, 32 bytes */
    TEST_ASSERT_NULL(lamp_wifi_cred_too_long(ssid, NULL));
}

void test_cred_too_long_refuses_a_65_character_password(void)
{
    char pass[70];
    fill(pass, 'p', 65);
    TEST_ASSERT_EQUAL_STRING("Password too long (64 characters max)",
                             lamp_wifi_cred_too_long("net", pass));
}

void test_cred_too_long_accepts_the_limits_exactly(void)
{
    char ssid[33], pass[65];
    fill(ssid, 's', 32);
    fill(pass, 'f', 64);   /* a 64-hex-digit PSK */
    TEST_ASSERT_NULL(lamp_wifi_cred_too_long(ssid, pass));
}

void test_cred_too_long_has_no_lower_bound(void)
{
    /* WEP keys are 5 or 13 characters, an open network has no password,
     * and a missing password field arrives as NULL. */
    TEST_ASSERT_NULL(lamp_wifi_cred_too_long("net", "abcde"));
    TEST_ASSERT_NULL(lamp_wifi_cred_too_long("net", "abcdefghijklm"));
    TEST_ASSERT_NULL(lamp_wifi_cred_too_long("net", ""));
    TEST_ASSERT_NULL(lamp_wifi_cred_too_long("net", NULL));
    TEST_ASSERT_NULL(lamp_wifi_cred_too_long(NULL, NULL));
}

void test_cred_quoted_needs_two_characters(void)
{
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted(NULL));
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted(""));
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted("\""));   /* one quote is not a pair */
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted("'"));
    TEST_ASSERT_FALSE(lamp_wifi_cred_quoted("MyNetwork"));
}

int main(void)
{
    UNITY_BEGIN();

    /* BUG-191 quoted credentials */
    RUN_TEST(test_cred_quoted_detects_a_matched_double_quote_pair);
    RUN_TEST(test_cred_quoted_detects_a_matched_single_quote_pair);
    RUN_TEST(test_cred_quoted_ignores_unmatched_and_interior_quotes);
    RUN_TEST(test_cred_quoted_needs_two_characters);

    /* BUG-455 credential length */
    RUN_TEST(test_cred_too_long_refuses_a_33_byte_ssid);
    RUN_TEST(test_cred_too_long_counts_ssid_bytes_not_characters);
    RUN_TEST(test_cred_too_long_refuses_a_65_character_password);
    RUN_TEST(test_cred_too_long_accepts_the_limits_exactly);
    RUN_TEST(test_cred_too_long_has_no_lower_bound);

    /* BUG-204 regression */
    RUN_TEST(test_sta_config_scans_all_channels);
    RUN_TEST(test_sta_config_sorts_by_signal);
    RUN_TEST(test_zeroed_config_would_have_been_fast_scan);

    /* Security posture */
    RUN_TEST(test_sta_config_sets_pmf_capable_not_required);
    RUN_TEST(test_sta_config_sets_sae_pwe_both);
    RUN_TEST(test_sta_config_authmode_threshold_is_open);

    /* Credentials */
    RUN_TEST(test_sta_config_copies_credentials);
    RUN_TEST(test_sta_config_null_credentials_are_empty_not_a_crash);
    RUN_TEST(test_sta_config_overlong_credentials_are_truncated_to_the_field);
    RUN_TEST(test_sta_config_keeps_a_full_length_ssid_and_password);
    RUN_TEST(test_sta_config_clears_stale_fields);

    /* Re-assert */
    RUN_TEST(test_reassert_applies_policy_without_touching_credentials);
    RUN_TEST(test_reassert_clears_the_ap_pin);

    /* Null safety */
    RUN_TEST(test_null_config_does_not_crash);

    /* Scan-list collapse */
    RUN_TEST(test_collapse_merges_duplicate_ssids_keeping_strongest);
    RUN_TEST(test_collapse_takes_strongest_even_when_weak_node_comes_first);
    RUN_TEST(test_collapse_sorts_strongest_first);
    RUN_TEST(test_collapse_drops_hidden_networks);
    RUN_TEST(test_collapse_bounded_output_keeps_the_strongest);
    RUN_TEST(test_collapse_empty_and_null_inputs);

    return UNITY_END();
}
