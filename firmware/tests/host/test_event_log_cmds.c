// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Serial console command parser tests (BUG-137)
 *
 * event_log_parse_command() classifies lines received by the event-log
 * serial listener. It is the parsing half of the TEST:* command family the
 * on-device suites drive over serial (mock temperature injection, thermal
 * and heap introspection) — shared-library change, host-proven here per §6.
 *
 * Execution gating (TEST:* only acts under CONFIG_SMARTLAMP_TEST_API) lives
 * in event_log_lite.c and is verified on-device; parsing is unconditional
 * and fully covered here.
 */

#include "unity.h"
#include "event_log.h"

#include <math.h>

void setUp(void) {}
void tearDown(void) {}

/* ── Recognition ─────────────────────────────────────────────────────── */

static void test_dump_log_recognised(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_DUMP_LOG,
                      event_log_parse_command("DUMP_LOG", NULL));
}

static void test_get_thermal_recognised(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_GET_THERMAL,
                      event_log_parse_command("TEST:GET_THERMAL", NULL));
}

static void test_clear_temp_recognised(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_CLEAR_TEMP,
                      event_log_parse_command("TEST:CLEAR_TEMP", NULL));
}

static void test_get_heap_recognised(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_GET_HEAP,
                      event_log_parse_command("TEST:GET_HEAP", NULL));
}

static void test_get_xfer_cap_recognised(void)
{
    /* BUG-18 (v0.5.0 M3): the dim-during-OTA bench observable. */
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_GET_XFER_CAP,
                      event_log_parse_command("TEST:GET_XFER_CAP", NULL));
    /* Exact-match discipline like every other TEST verb. */
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:GET_XFER_CAP ", NULL));
}

/* ── BUG-26: the deliberate panic behind the core-dump round trip ───── */

static void test_crash_recognised(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_CRASH,
                      event_log_parse_command("TEST:CRASH", NULL));
}

static void test_crash_is_exact_match_only(void)
{
    /* A verb that reboots the board must not fire on a near miss: no
     * trailing space, no argument, no prefix match, no lower case. */
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:CRASH ", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:CRASH 1", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:CRASHED", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:CRAS", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("test:crash", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("CRASH", NULL));
}

static void test_crash_leaves_the_argument_untouched(void)
{
    float arg = 42.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_CRASH,
                      event_log_parse_command("TEST:CRASH", &arg));
    TEST_ASSERT_EQUAL_FLOAT(42.0f, arg);
}

/* ── BUG-28: heap-pressure injection verbs (GAP-39) ─────────────────── */

static void test_free_heap_recognised(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_FREE_HEAP,
                      event_log_parse_command("TEST:FREE_HEAP", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:FREE_HEAP ", NULL));
}

static void test_alloc_heap_parses_byte_count(void)
{
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_ALLOC_HEAP,
                      event_log_parse_command("TEST:ALLOC_HEAP 40960", &arg));
    TEST_ASSERT_EQUAL_FLOAT(40960.0f, arg);
}

static void test_alloc_heap_rejects_garbage_and_non_positive(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:ALLOC_HEAP", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:ALLOC_HEAP abc", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:ALLOC_HEAP 0", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:ALLOC_HEAP -5", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:ALLOC_HEAP 12 junk", NULL));
}

/* ── BUG-294: raw power-on byte seam ─────────────────────────────────── */

static void test_set_pwr_on_raw_parses_a_byte(void)
{
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_SET_PWR_ON_RAW,
                      event_log_parse_command("TEST:SET_PWR_ON_RAW 255", &arg));
    TEST_ASSERT_EQUAL_FLOAT(255.0f, arg);
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_SET_PWR_ON_RAW,
                      event_log_parse_command("TEST:SET_PWR_ON_RAW 0", &arg));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, arg);
}

static void test_set_pwr_on_raw_rejects_out_of_byte_range(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:SET_PWR_ON_RAW 256", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:SET_PWR_ON_RAW -1", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:SET_PWR_ON_RAW", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:SET_PWR_ON_RAW ff", NULL));
}

/* ── SET_TEMP argument parsing ───────────────────────────────────────── */

static void test_set_temp_parses_value(void)
{
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_SET_TEMP,
                      event_log_parse_command("TEST:SET_TEMP 65.5", &arg));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 65.5f, arg);
}

static void test_set_temp_negative_value(void)
{
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_SET_TEMP,
                      event_log_parse_command("TEST:SET_TEMP -12.25", &arg));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, -12.25f, arg);
}

static void test_set_temp_integer_value(void)
{
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_SET_TEMP,
                      event_log_parse_command("TEST:SET_TEMP 80", &arg));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 80.0f, arg);
}

static void test_set_temp_null_arg_pointer_is_safe(void)
{
    /* The caller may not care about the value — must not crash. */
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_SET_TEMP,
                      event_log_parse_command("TEST:SET_TEMP 42.0", NULL));
}

/* ── SET_ADC_MV argument parsing (BUG-123 mock-ADC hook) ─────────────── */

static void test_set_adc_mv_parses_value(void)
{
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_SET_ADC_MV,
                      event_log_parse_command("TEST:SET_ADC_MV 40", &arg));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 40.0f, arg);
}

static void test_clear_adc_recognised(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_CLEAR_ADC,
                      event_log_parse_command("TEST:CLEAR_ADC", NULL));
}

static void test_set_adc_mv_negative_rejected(void)
{
    /* Negative millivolts are the hook's own inactive sentinel — refuse. */
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:SET_ADC_MV -5", NULL));
}

static void test_set_adc_mv_non_numeric_rejected(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:SET_ADC_MV xyz", NULL));
}

/* ── Malformed input never half-parses ───────────────────────────────── */

static void test_set_temp_non_numeric_rejected(void)
{
    float arg = 99.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:SET_TEMP abc", &arg));
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 99.0f, arg); /* untouched */
}

static void test_set_temp_trailing_junk_rejected(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:SET_TEMP 65.5x", NULL));
}

static void test_set_temp_missing_value_rejected(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:SET_TEMP ", NULL));
}

static void test_unknown_lines_ignored(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE, event_log_parse_command("", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE, event_log_parse_command(NULL, NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:UNKNOWN", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("dump_log", NULL)); /* case-sensitive */
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("DUMP_LOGX", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command(" TEST:GET_HEAP", NULL)); /* no trim */
}

/* ── BUG-166: TEST:BUTTON <hold_ms> ─────────────────────────────────────── */

void test_button_parses_hold_ms(void)
{
    float arg = -1.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_BUTTON,
                      event_log_parse_command("TEST:BUTTON 120", &arg));
    TEST_ASSERT_EQUAL_FLOAT(120.0f, arg);
}

void test_button_accepts_zero(void)
{
    /* 0 ms is a legitimate probe: below debounce, so it must be ignored by the
     * state machine rather than rejected by the parser. ZB-60 relies on the
     * short-press case being expressible. */
    float arg = -1.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_BUTTON,
                      event_log_parse_command("TEST:BUTTON 0", &arg));
    TEST_ASSERT_EQUAL_FLOAT(0.0f, arg);
}

void test_button_without_an_argument_is_refused(void)
{
    /* "TEST:BUTTON" has no trailing space, so it never reaches the number
     * parser — it must not fall through to some other command either. */
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:BUTTON", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("TEST:BUTTON ", NULL));
}

void test_button_rejects_junk_rather_than_half_parsing(void)
{
    /* A half-parsed hold is a press of surprising length, and 10 s of surprise
     * is a factory reset. Refuse anything that is not cleanly a number. */
    const char *bad[] = {
        "TEST:BUTTON abc",
        "TEST:BUTTON 120ms",
        "TEST:BUTTON 12 34",
        "TEST:BUTTON -5",
        "TEST:BUTTON +",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        float arg = -1.0f;
        TEST_ASSERT_EQUAL_MESSAGE(EVENT_LOG_CMD_NONE,
                                  event_log_parse_command(bad[i], &arg),
                                  bad[i]);
    }
}

void test_button_is_recognised_even_though_only_test_api_executes_it(void)
{
    /* Recognition and execution are deliberately separate (BUG-137): the
     * parser always classifies TEST:*, and a production build simply does not
     * act on it — rather than answering differently and leaking that the
     * command family exists. */
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_BUTTON,
                      event_log_parse_command("TEST:BUTTON 500", &arg));
}

void test_button_does_not_shadow_other_commands(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_DUMP_LOG,
                      event_log_parse_command("DUMP_LOG", NULL));
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_SET_TEMP,
                      event_log_parse_command("TEST:SET_TEMP 42.5", &arg));
    TEST_ASSERT_EQUAL_FLOAT(42.5f, arg);
}

/* ── BUG-236: TEST:TRUNCATE_PRESET <slot> ───────────────────────────────── */

void test_truncate_preset_parses_slot(void)
{
    float arg = -1.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_TRUNCATE_PRESET,
                      event_log_parse_command("TEST:TRUNCATE_PRESET 6", &arg));
    TEST_ASSERT_EQUAL_FLOAT(6.0f, arg);
}

void test_truncate_preset_rejects_slot_zero_and_junk(void)
{
    /* Slots are 1-based. A 0 or a negative would reach preset_manager as an
     * out-of-range slot; refusing here keeps the failure at the console where
     * it is readable. */
    const char *bad[] = {
        "TEST:TRUNCATE_PRESET 0",
        "TEST:TRUNCATE_PRESET -1",
        "TEST:TRUNCATE_PRESET six",
        "TEST:TRUNCATE_PRESET",
        "TEST:TRUNCATE_PRESET 6x",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        float arg = -1.0f;
        TEST_ASSERT_EQUAL_MESSAGE(EVENT_LOG_CMD_NONE,
                                  event_log_parse_command(bad[i], &arg),
                                  bad[i]);
    }
}

void test_truncate_preset_does_not_shadow_button(void)
{
    /* Both are TEST: commands added together; a prefix mix-up would make one
     * silently unreachable. */
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_BUTTON,
                      event_log_parse_command("TEST:BUTTON 100", &arg));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_TRUNCATE_PRESET,
                      event_log_parse_command("TEST:TRUNCATE_PRESET 2", &arg));
}

/* BUG-193: the persisted cross-boot history. DUMP_LOG stays the current-boot
 * RAM ring, whose per-boot timestamp monotonicity the device suites assert. */
void test_dump_log_all_recognised(void)
{
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_DUMP_LOG_ALL,
                      event_log_parse_command("DUMP_LOG_ALL", NULL));
}

void test_dump_log_all_does_not_shadow_dump_log(void)
{
    /* The two tokens share a prefix. Each must classify as itself — a
     * DUMP_LOG_ALL that answered with this boot only would look like it
     * worked, and quietly hide every previous boot. */
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_DUMP_LOG,
                      event_log_parse_command("DUMP_LOG", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_DUMP_LOG_ALL,
                      event_log_parse_command("DUMP_LOG_ALL", NULL));
    /* And neither swallows a near-miss. */
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("DUMP_LOG_AL", NULL));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
                      event_log_parse_command("DUMP_LOG_ALLX", NULL));
}


/* =========================================================================
 * Line routing (BUG-157)
 *
 * The console listener owns stdin for every firmware that has one, so the USB
 * Serial API registers a sink on it rather than adding a second reader. What
 * decides where a line goes is this one classifier, and the risk it carries
 * is symmetrical: route a console command to the sink and DUMP_LOG stops
 * working; route an API frame to the parser and every request is silently
 * dropped.
 *
 * REQ 11.1.
 * ========================================================================= */

void test_json_line_goes_to_the_sink(void)
{
    TEST_ASSERT_TRUE(event_log_line_is_json("{\"method\":\"GET\",\"path\":\"/api/state\"}"));
    TEST_ASSERT_TRUE(event_log_line_is_json("{}"));
}

void test_leading_whitespace_does_not_hide_a_frame(void)
{
    TEST_ASSERT_TRUE(event_log_line_is_json("   {\"method\":\"GET\"}"));
    TEST_ASSERT_TRUE(event_log_line_is_json("\t{\"method\":\"GET\"}"));
}

void test_console_commands_are_not_json(void)
{
    TEST_ASSERT_FALSE(event_log_line_is_json("DUMP_LOG"));
    TEST_ASSERT_FALSE(event_log_line_is_json("DUMP_LOG_ALL"));
    TEST_ASSERT_FALSE(event_log_line_is_json("TEST:GET_THERMAL"));
    TEST_ASSERT_FALSE(event_log_line_is_json("TEST:SET_TEMP 42.0"));
}

void test_console_commands_still_parse_after_a_json_line(void)
{
    /* The classifier is stateless, so a frame cannot leave the parser in a
     * mode where the next DUMP_LOG is missed. Assert it rather than assume
     * it — this is the regression USB-09 checks on hardware. */
    float arg = 0.0f;
    TEST_ASSERT_TRUE(event_log_line_is_json("{\"method\":\"GET\",\"path\":\"/api/info\"}"));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_DUMP_LOG,
                      event_log_parse_command("DUMP_LOG", &arg));
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_TEST_GET_THERMAL,
                      event_log_parse_command("TEST:GET_THERMAL", &arg));
}

void test_a_frame_is_never_a_console_command(void)
{
    /* Belt and braces: even if routing were wrong, the parser must not find
     * a command hiding in a JSON line. */
    float arg = 0.0f;
    TEST_ASSERT_EQUAL(EVENT_LOG_CMD_NONE,
        event_log_parse_command("{\"method\":\"POST\",\"path\":\"/api/reboot\"}", &arg));
}

void test_json_like_but_not_leading_brace(void)
{
    TEST_ASSERT_FALSE(event_log_line_is_json("x{\"a\":1}"));
    TEST_ASSERT_FALSE(event_log_line_is_json("[1,2]"));
    TEST_ASSERT_FALSE(event_log_line_is_json("\"str\""));
}

void test_empty_and_null_lines_are_not_json(void)
{
    TEST_ASSERT_FALSE(event_log_line_is_json(""));
    TEST_ASSERT_FALSE(event_log_line_is_json("   "));
    TEST_ASSERT_FALSE(event_log_line_is_json(NULL));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_dump_log_recognised);
    RUN_TEST(test_dump_log_all_recognised);
    RUN_TEST(test_dump_log_all_does_not_shadow_dump_log);
    RUN_TEST(test_get_thermal_recognised);
    RUN_TEST(test_clear_temp_recognised);
    RUN_TEST(test_get_heap_recognised);
    RUN_TEST(test_get_xfer_cap_recognised);
    RUN_TEST(test_crash_recognised);
    RUN_TEST(test_crash_is_exact_match_only);
    RUN_TEST(test_crash_leaves_the_argument_untouched);
    RUN_TEST(test_free_heap_recognised);
    RUN_TEST(test_alloc_heap_parses_byte_count);
    RUN_TEST(test_alloc_heap_rejects_garbage_and_non_positive);
    RUN_TEST(test_set_pwr_on_raw_parses_a_byte);
    RUN_TEST(test_set_pwr_on_raw_rejects_out_of_byte_range);
    RUN_TEST(test_set_temp_parses_value);
    RUN_TEST(test_set_temp_negative_value);
    RUN_TEST(test_set_temp_integer_value);
    RUN_TEST(test_set_temp_null_arg_pointer_is_safe);
    RUN_TEST(test_set_adc_mv_parses_value);
    RUN_TEST(test_clear_adc_recognised);
    RUN_TEST(test_set_adc_mv_negative_rejected);
    RUN_TEST(test_set_adc_mv_non_numeric_rejected);
    RUN_TEST(test_set_temp_non_numeric_rejected);
    RUN_TEST(test_set_temp_trailing_junk_rejected);
    RUN_TEST(test_set_temp_missing_value_rejected);
    RUN_TEST(test_unknown_lines_ignored);
    RUN_TEST(test_button_parses_hold_ms);
    RUN_TEST(test_button_accepts_zero);
    RUN_TEST(test_button_without_an_argument_is_refused);
    RUN_TEST(test_button_rejects_junk_rather_than_half_parsing);
    RUN_TEST(test_button_is_recognised_even_though_only_test_api_executes_it);
    RUN_TEST(test_button_does_not_shadow_other_commands);
    RUN_TEST(test_truncate_preset_parses_slot);
    RUN_TEST(test_truncate_preset_rejects_slot_zero_and_junk);
    RUN_TEST(test_truncate_preset_does_not_shadow_button);

    RUN_TEST(test_json_line_goes_to_the_sink);
    RUN_TEST(test_leading_whitespace_does_not_hide_a_frame);
    RUN_TEST(test_console_commands_are_not_json);
    RUN_TEST(test_console_commands_still_parse_after_a_json_line);
    RUN_TEST(test_a_frame_is_never_a_console_command);
    RUN_TEST(test_json_like_but_not_leading_brace);
    RUN_TEST(test_empty_and_null_lines_are_not_json);
return UNITY_END();
}
