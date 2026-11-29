// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Same-Origin Check Unit Tests (SP-06)
 *
 * lamp_http_origin_allowed() decides whether a state-changing HTTP request
 * may run, judged by its Origin and Host headers. The setup portal applies it
 * to every POST route; the cases mirror custom-wifi's CW-06 check so the two
 * firmwares agree on what a cross-origin request is.
 */

#include "unity.h"
#include "lamp_http_origin.h"

void setUp(void) {}
void tearDown(void) {}

void test_same_origin_is_allowed(void)
{
    TEST_ASSERT_TRUE(lamp_http_origin_allowed("http://192.168.4.1", "192.168.4.1"));
    /* Hostnames compare case-insensitively; a port is part of both. */
    TEST_ASSERT_TRUE(lamp_http_origin_allowed("http://Alurix-Lamp.local", "alurix-lamp.local"));
    TEST_ASSERT_TRUE(lamp_http_origin_allowed("http://localhost:8080", "localhost:8080"));
    /* The captive sheet can open the setup page under the hijacked probe
     * name; its own POSTs carry that name as both Origin and Host. */
    TEST_ASSERT_TRUE(lamp_http_origin_allowed("http://captive.apple.com", "captive.apple.com"));
}

void test_absent_origin_is_allowed(void)
{
    /* curl, scripts and the device suites send no Origin. */
    TEST_ASSERT_TRUE(lamp_http_origin_allowed(NULL, "192.168.4.1"));
    TEST_ASSERT_TRUE(lamp_http_origin_allowed("", "192.168.4.1"));
    TEST_ASSERT_TRUE(lamp_http_origin_allowed("  ", NULL));
}

void test_cross_origin_is_refused(void)
{
    TEST_ASSERT_FALSE(lamp_http_origin_allowed("https://evil.example", "192.168.4.1"));
    /* Sandboxed frames, file: pages and no-referrer policies send "null". */
    TEST_ASSERT_FALSE(lamp_http_origin_allowed("null", "192.168.4.1"));
    /* A prefix or suffix of the host is a different site. */
    TEST_ASSERT_FALSE(lamp_http_origin_allowed("http://192.168.4.1.evil.example", "192.168.4.1"));
    TEST_ASSERT_FALSE(lamp_http_origin_allowed("http://192.168.4.1", "192.168.4.10"));
    /* Same host on another port is another origin. */
    TEST_ASSERT_FALSE(lamp_http_origin_allowed("http://192.168.4.1:8080", "192.168.4.1"));
    /* Non-web schemes never match. */
    TEST_ASSERT_FALSE(lamp_http_origin_allowed("chrome-extension://abc", "abc"));
}

void test_origin_without_host_is_refused(void)
{
    /* An Origin with no Host to compare against cannot be proven same-site. */
    TEST_ASSERT_FALSE(lamp_http_origin_allowed("http://192.168.4.1", NULL));
    TEST_ASSERT_FALSE(lamp_http_origin_allowed("http://192.168.4.1", ""));
    TEST_ASSERT_FALSE(lamp_http_origin_allowed("http://", ""));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_same_origin_is_allowed);
    RUN_TEST(test_absent_origin_is_allowed);
    RUN_TEST(test_cross_origin_is_refused);
    RUN_TEST(test_origin_without_host_is_refused);
    return UNITY_END();
}
