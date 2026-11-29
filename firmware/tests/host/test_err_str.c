// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — lamp_err_str() unit tests (BUG-343)
 *
 * The beta-tester report that opened BUG-343 read "Update check failed:
 * UNKNOWN ERROR" on every surface because esp_err_to_name()'s table is
 * compiled out of custom-wifi and the portal, and because a non-200 manifest
 * reply is folded into ESP_ERR_HTTP_BASE + status, which no table names.
 * These tests pin the three properties the helper exists for: HTTP statuses
 * render as "HTTP N", the codes the OTA paths produce have a name, and an
 * unknown code renders as a hex number — never a category word.
 */
#include "unity.h"
#include "esp_err.h"
#include "lamp_err_str.h"

/* The table itself is file-static; compile the module in so the length test
 * can walk every entry (CMake no longer links lamp_err_str.c into this
 * executable separately). */
#include "../../shared/src/lamp_err_str.c"

#include <string.h>

/* The mock esp_http_client.h defines ESP_ERR_HTTP_BASE = 0x7000, matching
 * IDF; the helper carries its own literal so the two are asserted equal. */
#include "esp_http_client.h"

static char buf[LAMP_ERR_STR_LEN];

void setUp(void) { memset(buf, 0, sizeof(buf)); }
void tearDown(void) {}

/* --- HTTP status folding (the manifest fetch's composite code) --- */

static void test_http_status_codes_render_as_http_n(void)
{
    TEST_ASSERT_EQUAL_STRING("HTTP 404",
                             lamp_err_str(ESP_ERR_HTTP_BASE + 404, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("HTTP 503",
                             lamp_err_str(ESP_ERR_HTTP_BASE + 503, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("HTTP 100",
                             lamp_err_str(ESP_ERR_HTTP_BASE + 100, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("HTTP 599",
                             lamp_err_str(ESP_ERR_HTTP_BASE + 599, buf, sizeof(buf)));
}

static void test_http_client_own_codes_are_named_not_status(void)
{
    /* +2 is ESP_ERR_HTTP_CONNECT, not "HTTP 2". */
    TEST_ASSERT_EQUAL_STRING("connect failed (0x7002)",
                             lamp_err_str(ESP_ERR_HTTP_BASE + 2, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("read timeout (0x700b)",
                             lamp_err_str(ESP_ERR_HTTP_BASE + 11, buf, sizeof(buf)));
    /* +600 is outside the status range and unnamed → hex. */
    TEST_ASSERT_EQUAL_STRING("0x7258",
                             lamp_err_str(ESP_ERR_HTTP_BASE + 600, buf, sizeof(buf)));
}

/* --- Named codes the OTA / manifest / NVS / Wi-Fi paths produce --- */

static void test_generic_codes_have_names(void)
{
    TEST_ASSERT_EQUAL_STRING("ok",               lamp_err_str(ESP_OK, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("failed (-1)",      lamp_err_str(ESP_FAIL, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("out of memory (0x101)",    lamp_err_str(ESP_ERR_NO_MEM, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("invalid state (0x103)",    lamp_err_str(ESP_ERR_INVALID_STATE, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("not found (0x105)",        lamp_err_str(ESP_ERR_NOT_FOUND, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("timeout (0x107)",          lamp_err_str(0x107, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("invalid response (0x108)", lamp_err_str(ESP_ERR_INVALID_RESPONSE, buf, sizeof(buf)));
}

static void test_tls_ota_nvs_wifi_codes_have_names(void)
{
    TEST_ASSERT_EQUAL_STRING("DNS lookup failed (0x8001)",        lamp_err_str(0x8001, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("connect timeout (0x8006)",          lamp_err_str(0x8006, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("TLS handshake failed (0x801a)",     lamp_err_str(0x801A, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("firmware image invalid (0x1503)",   lamp_err_str(0x1503, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("image header invalid (0x2002)",     lamp_err_str(0x2002, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("setting not found (0x1102)",        lamp_err_str(ESP_ERR_NVS_NOT_FOUND, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("storage full (0x1105)",             lamp_err_str(0x1105, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("Wi-Fi timeout (0x300c)",            lamp_err_str(0x300C, buf, sizeof(buf)));
}

/* --- The property that matters most: no "UNKNOWN" anywhere --- */

static void test_unknown_code_is_hex_never_a_category_word(void)
{
    const char *s = lamp_err_str(0x4242, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("0x4242", s);
    TEST_ASSERT_NULL(strstr(s, "UNKNOWN"));
    TEST_ASSERT_NULL(strstr(s, "unknown"));

    /* A large unnamed code from a domain the table does not cover at all. */
    s = lamp_err_str(0xC003, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("0xc003", s);
}

static void test_every_named_string_fits_the_documented_length(void)
{
    /* LAMP_ERR_STR_LEN must hold the longest name — the callers size their
     * buffers by it. Walk the table's longest entry through the helper. */
    const char *s = lamp_err_str(0x1501, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("OTA slot is the running partition (0x1501)", s);
    TEST_ASSERT_TRUE(strlen(s) < LAMP_ERR_STR_LEN);
}

/* --- BUG-359: the number is always there; only "ok" and "HTTP N" omit it --- */

static void test_named_codes_carry_their_number(void)
{
    /* The owner can look a number up; a name alone cannot be resolved once
     * it is too generic ("failed") to act on. Hex for positive codes, decimal
     * for ESP_FAIL, and nothing for ESP_OK — "ok (0x0)" helps nobody. */
    TEST_ASSERT_EQUAL_STRING("ok", lamp_err_str(ESP_OK, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("failed (-1)", lamp_err_str(ESP_FAIL, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("not found (0x105)",
                             lamp_err_str(ESP_ERR_NOT_FOUND, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("invalid argument (0x102)",
                             lamp_err_str(0x102, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("invalid size (0x104)",
                             lamp_err_str(0x104, buf, sizeof(buf)));
    /* HTTP statuses are their own number. */
    TEST_ASSERT_EQUAL_STRING("HTTP 404",
                             lamp_err_str(ESP_ERR_HTTP_BASE + 404, buf, sizeof(buf)));
}

static void test_every_table_entry_fits_the_documented_length(void)
{
    /* Walk every code the table names through a LAMP_ERR_STR_LEN buffer and
     * demand no truncation: the callers size their buffers by that macro. */
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        char full[128];
        lamp_err_str(k_names[i].code, full, sizeof(full));
        lamp_err_str(k_names[i].code, buf, sizeof(buf));
        TEST_ASSERT_EQUAL_STRING_MESSAGE(full, buf, k_names[i].text);
    }
}

/* --- Buffer safety --- */

static void test_short_buffer_truncates_and_terminates(void)
{
    char small[6];
    memset(small, 'X', sizeof(small));
    const char *s = lamp_err_str(ESP_ERR_HTTP_BASE + 404, small, sizeof(small));
    TEST_ASSERT_EQUAL_PTR(small, s);
    TEST_ASSERT_EQUAL_STRING("HTTP ", s);      /* 5 chars + NUL */
}

static void test_null_or_zero_buffer_returns_printable_fallback(void)
{
    TEST_ASSERT_EQUAL_STRING("?", lamp_err_str(ESP_FAIL, NULL, 16));
    TEST_ASSERT_EQUAL_STRING("?", lamp_err_str(ESP_FAIL, buf, 0));
}

static void test_returns_the_callers_buffer(void)
{
    TEST_ASSERT_EQUAL_PTR(buf, lamp_err_str(ESP_OK, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_PTR(buf, lamp_err_str(0x4242, buf, sizeof(buf)));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_http_status_codes_render_as_http_n);
    RUN_TEST(test_http_client_own_codes_are_named_not_status);
    RUN_TEST(test_generic_codes_have_names);
    RUN_TEST(test_tls_ota_nvs_wifi_codes_have_names);
    RUN_TEST(test_unknown_code_is_hex_never_a_category_word);
    RUN_TEST(test_every_named_string_fits_the_documented_length);
    RUN_TEST(test_named_codes_carry_their_number);
    RUN_TEST(test_every_table_entry_fits_the_documented_length);
    RUN_TEST(test_short_buffer_truncates_and_terminates);
    RUN_TEST(test_null_or_zero_buffer_returns_printable_fallback);
    RUN_TEST(test_returns_the_callers_buffer);
    return UNITY_END();
}
