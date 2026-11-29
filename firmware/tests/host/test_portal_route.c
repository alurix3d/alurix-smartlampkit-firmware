// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal `GET /` routing tests (BUG-377)
 *
 * REQ §6.1 (Captive Portal Network Behavior): the portal is reachable on the
 * device's station address during setup, and REQ §6.13: captive probes on
 * the AP are redirected to the setup UI.
 *
 * BUG-377 (customer-reported, two v0.5.2 beta testers): the page on the
 * station address answered 303 -> http://192.168.4.1/ on every LAN but one,
 * because the serve/redirect decision was a Host-string allowlist containing
 * the development LAN's prefix.
 *
 * Compiles the REAL firmware/setup-portal/src/portal_route.c. The live cases
 * are SP-083/SP-084 in the portal device suites.
 */

#include "unity.h"
#include "portal_route.h"

void setUp(void) {}
void tearDown(void) {}

/* ---- Station side: there is nothing to capture ----------------------- */

static void test_station_side_serves_a_customer_lan_host(void)
{
    /* The exact Host both testers' browsers sent. */
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(false, "192.168.1.220"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(false, "192.168.5.17"));
}

static void test_station_side_serves_any_host(void)
{
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(false, "10.1.2.42"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(false, "lamp.home.arpa"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(false, "172.16.0.9:80"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(false, ""));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(false, NULL));
}

/* ---- AP side: still a captive portal --------------------------------- */

static void test_ap_side_serves_its_own_address(void)
{
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(true, "192.168.4.1"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(true, "192.168.4.1:80"));
    /* SP-062: the one non-IP hostname the AP side serves directly. */
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(true, "alurix.local"));
}

static void test_ap_side_serves_a_request_with_no_host(void)
{
    /* HTTP/1.0 clients and raw probes: the old handler served these too. */
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(true, NULL));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_SERVE, portal_root_decide(true, ""));
}

static void test_ap_side_redirects_captive_probes(void)
{
    /* SP-020 */
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT,
                      portal_root_decide(true, "connectivitycheck.gstatic.com"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT, portal_root_decide(true, "captive.apple.com"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT, portal_root_decide(true, "www.msftconnecttest.com"));
}

static void test_ap_side_redirects_lan_style_hosts(void)
{
    /* No LAN prefix is special on the AP side. The old allowlist held one;
     * SP-084 checks that exact prefix on the device. */
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT, portal_root_decide(true, "192.168.1.220"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT, portal_root_decide(true, "10.1.2.5"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT, portal_root_decide(true, "172.16.0.9"));
}

static void test_ap_side_matches_the_whole_address_not_a_prefix(void)
{
    /* The old strstr() check let these through. */
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT, portal_root_decide(true, "192.168.4.10"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT, portal_root_decide(true, "192.168.4.1.example.com"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT, portal_root_decide(true, "x192.168.4.1"));
    TEST_ASSERT_EQUAL(PORTAL_ROOT_REDIRECT, portal_root_decide(true, "alurix.local.evil.example"));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_station_side_serves_a_customer_lan_host);
    RUN_TEST(test_station_side_serves_any_host);
    RUN_TEST(test_ap_side_serves_its_own_address);
    RUN_TEST(test_ap_side_serves_a_request_with_no_host);
    RUN_TEST(test_ap_side_redirects_captive_probes);
    RUN_TEST(test_ap_side_redirects_lan_style_hosts);
    RUN_TEST(test_ap_side_matches_the_whole_address_not_a_prefix);
    return UNITY_END();
}
