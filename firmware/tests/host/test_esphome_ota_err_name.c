// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — ESPHome OTA response-code names (BUG-350)
 *
 * Both ESPHome OTA transports' on_error hooks receive the OTAResponseTypes
 * code as `x` and, until BUG-350, wrote the same constant line for every
 * cause. The event-log line now carries lamp_esphome_ota_err_name(x) plus
 * the hex code. This pins the table against ESPHome's ota_backend.h values
 * (2026.8.2 — the bench's 2026.4.4 is a strict subset) and the fallback for
 * codes it does not know: a name that can be grepped, never an empty string.
 */
#include "unity.h"
#include "../../esphome/lamp_ota_err_name.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static void test_documented_error_codes_have_their_esphome_names(void)
{
    /* The causes the bug report singles out. */
    TEST_ASSERT_EQUAL_STRING("MD5_MISMATCH",           lamp_esphome_ota_err_name(0x8B));
    TEST_ASSERT_EQUAL_STRING("WRITING_FLASH",          lamp_esphome_ota_err_name(0x83));
    TEST_ASSERT_EQUAL_STRING("ESP32_NOT_ENOUGH_SPACE", lamp_esphome_ota_err_name(0x89));
    TEST_ASSERT_EQUAL_STRING("NO_UPDATE_PARTITION",    lamp_esphome_ota_err_name(0x8A));
    TEST_ASSERT_EQUAL_STRING("AUTH_INVALID",           lamp_esphome_ota_err_name(0x82));
    TEST_ASSERT_EQUAL_STRING("MAGIC",                  lamp_esphome_ota_err_name(0x80));
    /* The rest of ota_backend.h's error block. */
    TEST_ASSERT_EQUAL_STRING("UPDATE_PREPARE",         lamp_esphome_ota_err_name(0x81));
    TEST_ASSERT_EQUAL_STRING("UPDATE_END",             lamp_esphome_ota_err_name(0x84));
    TEST_ASSERT_EQUAL_STRING("INVALID_BOOTSTRAPPING",  lamp_esphome_ota_err_name(0x85));
    TEST_ASSERT_EQUAL_STRING("VERSION_DOWNGRADE",      lamp_esphome_ota_err_name(0x93));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN_ERROR",          lamp_esphome_ota_err_name(0xFF));
}

static void test_http_request_platform_codes_are_named(void)
{
    /* ota_http_request.h: OTA_MD5_INVALID / OTA_BAD_URL / OTA_CONNECTION_ERROR
     * — the codes a stalled or unreachable download produces (BUG-282). */
    TEST_ASSERT_EQUAL_STRING("MD5_INVALID",      lamp_esphome_ota_err_name(0x10));
    TEST_ASSERT_EQUAL_STRING("BAD_URL",          lamp_esphome_ota_err_name(0x11));
    TEST_ASSERT_EQUAL_STRING("CONNECTION_ERROR", lamp_esphome_ota_err_name(0x12));
}

static void test_success_is_named_and_unknown_codes_fall_back(void)
{
    TEST_ASSERT_EQUAL_STRING("OK", lamp_esphome_ota_err_name(0x00));
    /* Status/handshake codes are not errors and are not on_error inputs;
     * a future ESPHome may add error codes this table has not seen. Either
     * way the caller still prints the hex value beside the name. */
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", lamp_esphome_ota_err_name(0x40));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", lamp_esphome_ota_err_name(0x94));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", lamp_esphome_ota_err_name(0x7F));
}

static void test_every_result_is_a_non_empty_string(void)
{
    for (int c = 0; c <= 0xFF; c++) {
        const char *n = lamp_esphome_ota_err_name((uint8_t)c);
        TEST_ASSERT_NOT_NULL(n);
        TEST_ASSERT_TRUE(strlen(n) > 0);
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_documented_error_codes_have_their_esphome_names);
    RUN_TEST(test_http_request_platform_codes_are_named);
    RUN_TEST(test_success_is_named_and_unknown_codes_fall_back);
    RUN_TEST(test_every_result_is_a_non_empty_string);
    return UNITY_END();
}
