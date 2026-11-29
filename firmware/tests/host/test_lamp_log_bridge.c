// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — logger.on_message line cleaner (BUG-350)
 *
 * The first bench dump after the ESP_LOGE → event-log bridge landed read
 *   [http_request.update] ^[[1;31m[E][http_request.update:098]^[[1;31m[update_task]^[[1;31m: Failed to fetch manifest from ht
 * — colour codes and a duplicated prefix ate the line and the URL was cut to
 * "ht". These cases pin the cleaner against that exact rendering.
 */
#include "unity.h"
#include "../../esphome/lamp_log_bridge.h"

#include <string.h>

static char out[160];

void setUp(void) { memset(out, 0, sizeof(out)); }
void tearDown(void) {}

static void test_strips_ansi_and_esphome_prefix_from_a_real_line(void)
{
    const char *raw = "\033[1;31m[E][http_request.update:098]\033[1;31m[update_task]\033[1;31m: "
                      "Failed to fetch manifest from http://192.0.2.10:8919/esphome/manifest.json\033[0m";
    TEST_ASSERT_EQUAL_STRING(
        "Failed to fetch manifest from http://192.0.2.10:8919/esphome/manifest.json",
        lamp_log_bridge_clean(raw, out, sizeof(out)));
}

static void test_prefix_without_task_group(void)
{
    const char *raw = "\033[0;31m[E][esp32_rmt_led_strip:118]: RMT channel creation failed: not found (0x105) (pin 19, 11 LEDs)\033[0m";
    TEST_ASSERT_EQUAL_STRING(
        "RMT channel creation failed: not found (0x105) (pin 19, 11 LEDs)",
        lamp_log_bridge_clean(raw, out, sizeof(out)));
}

static void test_plain_message_is_untouched(void)
{
    TEST_ASSERT_EQUAL_STRING("Timeout reading data",
                             lamp_log_bridge_clean("Timeout reading data", out, sizeof(out)));
}

static void test_message_starting_with_bracket_but_no_prefix_is_kept(void)
{
    /* A body that begins with '[' but is not followed by ": " is content. */
    TEST_ASSERT_EQUAL_STRING("[bad] value 7",
                             lamp_log_bridge_clean("[bad] value 7", out, sizeof(out)));
}

static void test_truncates_to_the_buffer(void)
{
    char small[12];
    TEST_ASSERT_EQUAL_STRING("Failed to f",
                             lamp_log_bridge_clean("Failed to fetch manifest", small, sizeof(small)));
}

static void test_null_and_empty_inputs_are_safe(void)
{
    TEST_ASSERT_EQUAL_STRING("", lamp_log_bridge_clean(NULL, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", lamp_log_bridge_clean("", out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", lamp_log_bridge_clean("x", NULL, 0));
    TEST_ASSERT_EQUAL_STRING("", lamp_log_bridge_clean("x", out, 0));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_strips_ansi_and_esphome_prefix_from_a_real_line);
    RUN_TEST(test_prefix_without_task_group);
    RUN_TEST(test_plain_message_is_untouched);
    RUN_TEST(test_message_starting_with_bracket_but_no_prefix_is_kept);
    RUN_TEST(test_truncates_to_the_buffer);
    RUN_TEST(test_null_and_empty_inputs_are_safe);
    return UNITY_END();
}
