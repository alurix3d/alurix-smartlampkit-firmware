// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Default Device Name Tests
 *
 * REQ §6.2 (Settings panel: Device Name): the factory-default device name is
 * "Alurix Smart Lamp Kit XXXX", where XXXX is the last two bytes of the
 * station MAC in upper-case hex. Both setup-portal (provisioning) and
 * custom-wifi (/api/config fallback) derive the default through this one
 * shared formatter, so the string can never drift between firmwares.
 */

#include "unity.h"
#include "lamp_device_name.h"
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static const uint8_t MAC_ABCD[6] = { 0x8C, 0xFD, 0x49, 0x0D, 0xAB, 0xCD };

void test_default_device_name_format(void)
{
    char buf[33];
    lamp_format_default_device_name(buf, sizeof(buf), MAC_ABCD);
    TEST_ASSERT_EQUAL_STRING("Alurix Smart Lamp Kit ABCD", buf);
}

void test_default_device_name_uppercase_hex(void)
{
    /* Low-nibble bytes must render as upper-case hex, zero-padded. */
    const uint8_t mac[6] = { 0x00, 0x00, 0x00, 0x00, 0x0e, 0x5f };
    char buf[33];
    lamp_format_default_device_name(buf, sizeof(buf), mac);
    TEST_ASSERT_EQUAL_STRING("Alurix Smart Lamp Kit 0E5F", buf);
}

void test_default_device_name_fits_ui_limit(void)
{
    /* The Web UI device-name input enforces maxlength=32; the default must
     * always fit with room to spare. */
    char buf[33];
    lamp_format_default_device_name(buf, sizeof(buf), MAC_ABCD);
    TEST_ASSERT_LESS_OR_EQUAL(32, (int)strlen(buf));
}

void test_default_device_name_truncation_is_safe(void)
{
    /* A too-small buffer must yield a NUL-terminated prefix, never overflow. */
    char buf[8];
    memset(buf, 0x7f, sizeof(buf));
    lamp_format_default_device_name(buf, sizeof(buf), MAC_ABCD);
    TEST_ASSERT_EQUAL_CHAR('\0', buf[7]);
    TEST_ASSERT_EQUAL_STRING("Alurix ", buf);
}

void test_default_device_name_zero_len_buffer(void)
{
    /* len==0 must be a no-op, not a write. */
    char guard[4] = "xyz";
    lamp_format_default_device_name(guard, 0, MAC_ABCD);
    TEST_ASSERT_EQUAL_STRING("xyz", guard);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_default_device_name_format);
    RUN_TEST(test_default_device_name_uppercase_hex);
    RUN_TEST(test_default_device_name_fits_ui_limit);
    RUN_TEST(test_default_device_name_truncation_is_safe);
    RUN_TEST(test_default_device_name_zero_len_buffer);
    return UNITY_END();
}
