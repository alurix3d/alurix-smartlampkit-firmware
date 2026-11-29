// SPDX-License-Identifier: GPL-3.0-only
/**
 * Host tests — custom-wifi API request validation (CW-10, CW-11)
 *
 * REQ §5.7: the endpoint contract both transports serve. These are the checks
 * api_handlers.c runs before it changes any state, against the REAL
 * api_validate.c: colour arrays, sparse pixel lists, IPv4 strings, the
 * static-IP configuration as a whole, and the device-name byte limit.
 */

#include "unity.h"
#include "api_validate.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static cJSON *parse(const char *json)
{
    cJSON *j = cJSON_Parse(json);
    TEST_ASSERT_NOT_NULL_MESSAGE(j, json);
    return j;
}

/* ---- api_parse_rgbw ------------------------------------------------- */

static void assert_color(const char *json, int r, int g, int b, int w)
{
    cJSON *j = parse(json);
    rgbw_color_t c = { 1, 2, 3, 4 };
    TEST_ASSERT_TRUE_MESSAGE(api_parse_rgbw(j, &c), json);
    TEST_ASSERT_EQUAL_UINT8(r, c.r);
    TEST_ASSERT_EQUAL_UINT8(g, c.g);
    TEST_ASSERT_EQUAL_UINT8(b, c.b);
    TEST_ASSERT_EQUAL_UINT8(w, c.w);
    cJSON_Delete(j);
}

static void assert_color_rejected(const char *json)
{
    cJSON *j = parse(json);
    rgbw_color_t c = { 1, 2, 3, 4 };
    TEST_ASSERT_FALSE_MESSAGE(api_parse_rgbw(j, &c), json);
    /* Rejected means untouched — no partial write. */
    TEST_ASSERT_EQUAL_UINT8(1, c.r);
    TEST_ASSERT_EQUAL_UINT8(4, c.w);
    cJSON_Delete(j);
}

void test_rgbw_in_range_passes_through(void)
{
    assert_color("[0, 128, 255, 7]", 0, 128, 255, 7);
}

void test_rgbw_out_of_range_clamps_not_wraps(void)
{
    /* The old cast wrapped 999 → 231 and -5 → 251. */
    assert_color("[999, -5, 256, -1]", 255, 0, 255, 0);
    assert_color("[1e12, -1e12, 0, 0]", 255, 0, 0, 0);
}

void test_rgbw_fraction_truncates(void)
{
    assert_color("[127.9, 0.5, 0, 0]", 127, 0, 0, 0);
}

void test_rgbw_non_numeric_or_wrong_shape_rejected(void)
{
    assert_color_rejected("[255, \"bad\", 0, 0]");
    assert_color_rejected("[255, null, 0, 0]");
    assert_color_rejected("[255, true, 0, 0]");
    assert_color_rejected("[255, 0, 0]");
    assert_color_rejected("[255, 0, 0, 0, 0]");
    assert_color_rejected("{\"r\": 255}");
    assert_color_rejected("\"#ff0000\"");
}

/* ---- api_check_sparse_pixels ---------------------------------------- */

static const char *sparse(const char *json)
{
    static char err[128];
    cJSON *j = parse(json);
    const char *e = api_check_sparse_pixels(j, 11);
    err[0] = '\0';
    if (e) strncpy(err, e, sizeof(err) - 1);
    cJSON_Delete(j);
    return e ? err : NULL;
}

void test_sparse_well_formed_frames_accepted(void)
{
    TEST_ASSERT_NULL(sparse("[0, [255,0,0,0]]"));
    TEST_ASSERT_NULL(sparse("[0, [255,0,0,0], 5, [0,0,0,255], 10, [0,255,255,0]]"));
    TEST_ASSERT_NULL(sparse("[3, [999,-5,0,0]]"));   /* clamps, not rejects */
}

void test_sparse_odd_length_rejected(void)
{
    /* The old loop stopped at arr_size - 1, so a trailing index was
     * ignored and the request answered 200. */
    const char *want = "Sparse format requires an even number of elements [index, color, ...]";
    TEST_ASSERT_EQUAL_STRING(want, sparse("[0]"));
    TEST_ASSERT_EQUAL_STRING(want, sparse("[0, [1,2,3,4], 5]"));
}

void test_sparse_any_bad_pair_rejects_whole_request(void)
{
    /* First pair valid, second bad: the old loop had already written the
     * first pair when it returned 400. The check now runs over all pairs
     * before the handler writes any. */
    TEST_ASSERT_EQUAL_STRING("Pixel index out of range",
                             sparse("[0, [111,222,0,0], 99, [0,0,0,0]]"));
    TEST_ASSERT_EQUAL_STRING("Pixel index out of range",
                             sparse("[0, [1,1,1,1], -1, [0,0,0,0]]"));
    TEST_ASSERT_EQUAL_STRING("Invalid color format (expected [r,g,b,w])",
                             sparse("[0, [1,1,1,1], 2, [0,\"x\",0,0]]"));
    TEST_ASSERT_EQUAL_STRING("Sparse format: expected index (number)",
                             sparse("[0, [1,1,1,1], [0,0,0,0], 2]"));
}

/* ---- api_is_valid_ipv4 ---------------------------------------------- */

void test_ipv4_accepts_usable_addresses(void)
{
    TEST_ASSERT_TRUE(api_is_valid_ipv4("192.168.1.150"));
    TEST_ASSERT_TRUE(api_is_valid_ipv4("255.255.255.0"));
    TEST_ASSERT_TRUE(api_is_valid_ipv4("172.16.0.1"));
    TEST_ASSERT_TRUE(api_is_valid_ipv4("1.1.1.1"));
    TEST_ASSERT_TRUE(api_is_valid_ipv4("0.0.0.1"));
    TEST_ASSERT_TRUE(api_is_valid_ipv4("255.255.255.254"));
}

void test_ipv4_rejects_malformed(void)
{
    const char *bad[] = {
        "", "999.1.1.1", "256.0.0.1", "1.2.3", "1.2.3.4.5", "1..2.3",
        ".1.2.3", "1.2.3.", "1.2.3.4 ", " 1.2.3.4", "a.b.c.d", "1.2.3.4x",
        "1234.1.1.1", "-1.2.3.4", "0x7f.0.0.1",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        TEST_ASSERT_FALSE_MESSAGE(api_is_valid_ipv4(bad[i]), bad[i]);
    }
    TEST_ASSERT_FALSE(api_is_valid_ipv4(NULL));
}

void test_ipv4_rejects_leading_zero_octets(void)
{
    /* lwIP's ipaddr_addr() reads "010" as octal 8: the address that would
     * be configured is not the one the user typed. */
    TEST_ASSERT_FALSE(api_is_valid_ipv4("192.168.001.010"));
    TEST_ASSERT_FALSE(api_is_valid_ipv4("010.20.30.40"));
    TEST_ASSERT_TRUE(api_is_valid_ipv4("10.20.30.40"));
}

void test_ipv4_rejects_any_and_broadcast(void)
{
    /* 255.255.255.255 is what ipaddr_addr() returns for garbage, so
     * wifi_manager cannot tell it from a parse failure; 0.0.0.0 is unset. */
    TEST_ASSERT_FALSE(api_is_valid_ipv4("0.0.0.0"));
    TEST_ASSERT_FALSE(api_is_valid_ipv4("255.255.255.255"));
}

/* ---- api_check_static_ip -------------------------------------------- */

static const api_static_ip_t NONE_STORED = { 0, "", "", "" };
static const api_static_ip_t GOOD_STORED = {
    1, "192.168.1.150", "255.255.255.0", "192.168.1.1" };
static const api_static_ip_t BAD_STORED = {
    1, "999.1.1.1", "255.255.255.0", "192.168.1.1" };

static const char *check_ip(const char *json, const api_static_ip_t *stored)
{
    static char err[128];
    cJSON *j = parse(json);
    const char *e = api_check_static_ip(j, stored);
    err[0] = '\0';
    if (e) strncpy(err, e, sizeof(err) - 1);
    cJSON_Delete(j);
    return e ? err : NULL;
}

void test_static_ip_full_valid_config_accepted(void)
{
    TEST_ASSERT_NULL(check_ip(
        "{\"static_ip_enabled\": 1, \"static_ip\": \"192.168.1.150\","
        " \"netmask\": \"255.255.255.0\", \"gateway\": \"192.168.1.1\","
        " \"dns\": \"1.1.1.1\"}", &NONE_STORED));
    TEST_ASSERT_NULL(check_ip(
        "{\"static_ip_enabled\": true, \"static_ip\": \"192.168.1.150\","
        " \"netmask\": \"255.255.255.0\", \"gateway\": \"192.168.1.1\"}",
        &NONE_STORED));
}

void test_static_ip_malformed_field_rejected_by_name(void)
{
    TEST_ASSERT_EQUAL_STRING("Invalid static_ip address", check_ip(
        "{\"static_ip_enabled\": 1, \"static_ip\": \"999.1.1.1\","
        " \"netmask\": \"255.255.255.0\", \"gateway\": \"192.168.1.1\"}",
        &NONE_STORED));
    TEST_ASSERT_EQUAL_STRING("Invalid netmask address",
                             check_ip("{\"netmask\": \"foo\"}", &NONE_STORED));
    TEST_ASSERT_EQUAL_STRING("Invalid gateway address",
                             check_ip("{\"gateway\": \"0.0.0.0\"}", &NONE_STORED));
    /* dns is optional, but a non-empty one must still be an address. */
    TEST_ASSERT_EQUAL_STRING("Invalid dns address",
                             check_ip("{\"dns\": \"1.1.1\"}", &NONE_STORED));
}

void test_static_ip_enable_without_addresses_rejected(void)
{
    const char *want = "static_ip_enabled requires valid static_ip, netmask, and gateway";
    TEST_ASSERT_EQUAL_STRING(want, check_ip(
        "{\"static_ip_enabled\": 1, \"static_ip\": \"\", \"netmask\": \"\","
        " \"gateway\": \"\"}", &NONE_STORED));
    TEST_ASSERT_EQUAL_STRING(want, check_ip("{\"static_ip_enabled\": 1}", &NONE_STORED));
    /* Gateway missing from both the body and NVS. */
    TEST_ASSERT_EQUAL_STRING(want, check_ip(
        "{\"static_ip_enabled\": 1, \"static_ip\": \"192.168.1.150\","
        " \"netmask\": \"255.255.255.0\"}", &NONE_STORED));
}

void test_static_ip_enable_falls_back_to_stored_values(void)
{
    /* Enabling alone is fine when NVS already holds a usable config. */
    TEST_ASSERT_NULL(check_ip("{\"static_ip_enabled\": 1}", &GOOD_STORED));
    /* Changing one field while enabled is checked with the stored rest. */
    TEST_ASSERT_NULL(check_ip("{\"static_ip\": \"192.168.1.151\"}", &GOOD_STORED));
    /* Blanking a field while static IP stays enabled is refused. */
    TEST_ASSERT_NOT_NULL(check_ip("{\"gateway\": \"\"}", &GOOD_STORED));
}

void test_static_ip_disable_always_allowed(void)
{
    /* The control page's "DHCP" save: must work even over a bad stored config. */
    TEST_ASSERT_NULL(check_ip("{\"static_ip_enabled\": 0}", &BAD_STORED));
    TEST_ASSERT_NULL(check_ip("{\"static_ip_enabled\": false}", &BAD_STORED));
    TEST_ASSERT_NULL(check_ip("{\"static_ip_enabled\": 0, \"static_ip\": \"\"}", &BAD_STORED));
}

void test_static_ip_unrelated_body_not_checked_against_stored(void)
{
    /* A unit that saved a bad config before this check existed must still
     * accept a name or thermal change. */
    TEST_ASSERT_NULL(check_ip("{\"device_name\": \"Desk\"}", &BAD_STORED));
    TEST_ASSERT_NULL(check_ip("{\"therm_mode\": 1, \"custom_thresh\": 55}", &BAD_STORED));
    TEST_ASSERT_NULL(check_ip("{\"dns\": \"1.1.1.1\"}", &BAD_STORED));
}

/* ---- api_utf8_prefix_len -------------------------------------------- */

void test_utf8_short_names_untouched(void)
{
    TEST_ASSERT_EQUAL_size_t(0, api_utf8_prefix_len("", 32));
    TEST_ASSERT_EQUAL_size_t(10, api_utf8_prefix_len("Smart Lamp", 32));
    /* Exactly 32 bytes, ending in a 2-byte character: kept whole. */
    TEST_ASSERT_EQUAL_size_t(32, api_utf8_prefix_len(
        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\xc3\xa9", 32));
}

void test_utf8_ascii_cut_at_limit(void)
{
    char s[65];
    memset(s, 'A', 64);
    s[64] = '\0';
    TEST_ASSERT_EQUAL_size_t(32, api_utf8_prefix_len(s, 32));
}

/* A 31-byte ASCII run followed by `ch` (and a tail), so the 32-byte cut lands
 * one byte into `ch`: the whole character must be dropped. */
static size_t cut_after_31(const char *ch)
{
    char s[64];
    memset(s, 'A', 31);
    s[31] = '\0';
    strcat(s, ch);
    strcat(s, "ZZ");
    return api_utf8_prefix_len(s, 32);
}

void test_utf8_two_byte_char_not_split(void)
{
    TEST_ASSERT_EQUAL_size_t(31, cut_after_31("\xc3\xa9"));            /* é */
}

void test_utf8_three_byte_char_not_split(void)
{
    TEST_ASSERT_EQUAL_size_t(31, cut_after_31("\xe2\x82\xac"));        /* € */
    /* Cut two bytes into the 3-byte character. */
    char s[64];
    memset(s, 'A', 30);
    s[30] = '\0';
    strcat(s, "\xe2\x82\xac" "ZZ");
    TEST_ASSERT_EQUAL_size_t(30, api_utf8_prefix_len(s, 32));
}

void test_utf8_four_byte_char_not_split(void)
{
    TEST_ASSERT_EQUAL_size_t(31, cut_after_31("\xf0\x9f\x92\xa1"));    /* 💡 */
    /* Cut three bytes into the 4-byte character. */
    char s[64];
    memset(s, 'A', 29);
    s[29] = '\0';
    strcat(s, "\xf0\x9f\x92\xa1" "ZZ");
    TEST_ASSERT_EQUAL_size_t(29, api_utf8_prefix_len(s, 32));
}

void test_utf8_all_multibyte_name(void)
{
    /* Eleven 3-byte characters = 33 bytes: ten fit (30 bytes). */
    char s[64] = "";
    for (int i = 0; i < 11; i++) strcat(s, "\xe2\x82\xac");
    TEST_ASSERT_EQUAL_size_t(30, api_utf8_prefix_len(s, 32));
}

/* The web page streams brightness and color while a finger moves; only
 * power and effect changes reach the persistent event log. */
static void test_state_log_skips_brightness_and_color_steps(void)
{
    TEST_ASSERT_FALSE(api_state_change_is_logged(true, 0, true, 0));
    TEST_ASSERT_FALSE(api_state_change_is_logged(false, 3, false, 3));
}

static void test_state_log_keeps_power_and_effect_changes(void)
{
    TEST_ASSERT_TRUE(api_state_change_is_logged(false, 0, true, 0));
    TEST_ASSERT_TRUE(api_state_change_is_logged(true, 0, false, 0));
    TEST_ASSERT_TRUE(api_state_change_is_logged(true, 0, true, 4));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_rgbw_in_range_passes_through);
    RUN_TEST(test_rgbw_out_of_range_clamps_not_wraps);
    RUN_TEST(test_rgbw_fraction_truncates);
    RUN_TEST(test_rgbw_non_numeric_or_wrong_shape_rejected);
    RUN_TEST(test_sparse_well_formed_frames_accepted);
    RUN_TEST(test_sparse_odd_length_rejected);
    RUN_TEST(test_sparse_any_bad_pair_rejects_whole_request);
    RUN_TEST(test_ipv4_accepts_usable_addresses);
    RUN_TEST(test_ipv4_rejects_malformed);
    RUN_TEST(test_ipv4_rejects_leading_zero_octets);
    RUN_TEST(test_ipv4_rejects_any_and_broadcast);
    RUN_TEST(test_static_ip_full_valid_config_accepted);
    RUN_TEST(test_static_ip_malformed_field_rejected_by_name);
    RUN_TEST(test_static_ip_enable_without_addresses_rejected);
    RUN_TEST(test_static_ip_enable_falls_back_to_stored_values);
    RUN_TEST(test_static_ip_disable_always_allowed);
    RUN_TEST(test_static_ip_unrelated_body_not_checked_against_stored);
    RUN_TEST(test_utf8_short_names_untouched);
    RUN_TEST(test_utf8_ascii_cut_at_limit);
    RUN_TEST(test_utf8_two_byte_char_not_split);
    RUN_TEST(test_utf8_three_byte_char_not_split);
    RUN_TEST(test_utf8_four_byte_char_not_split);
    RUN_TEST(test_utf8_all_multibyte_name);
    RUN_TEST(test_state_log_skips_brightness_and_color_steps);
    RUN_TEST(test_state_log_keeps_power_and_effect_changes);
    return UNITY_END();
}
