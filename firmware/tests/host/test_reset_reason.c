// SPDX-License-Identifier: GPL-3.0-only
/**
 * BUG-248: reset-reason classification.
 *
 * The bug asked for "a panic/rst: line" from the board and never got one, for
 * two reasons that this module fixes together:
 *   1. no firmware ever logged WHY it reset, and
 *   2. the ROM's own `rst:0x..` banner is emitted while the USB-JTAG CDC
 *      device is still re-enumerating, so the host never captures it.
 *
 * The name strings below are a CONTRACT: the on-device suite greps the event
 * log and serial for them, so renaming one silently blinds that detector.
 */

#include "unity.h"
#include <string.h>

#include "esp_system.h"
#include "lamp_reset_reason.h"

#include <stdarg.h>
#include <stdio.h>

/* ── Host sinks for the two things the module reaches out to ────────────── */

static esp_reset_reason_t s_fake_reason = ESP_RST_UNKNOWN;
esp_reset_reason_t esp_reset_reason(void) { return s_fake_reason; }

static char s_logged[256];
static int  s_log_calls;
void event_log_write(const char *tag, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vsnprintf(s_logged, sizeof(s_logged), format, ap);
    va_end(ap);
    (void)tag;
    s_log_calls++;
}

void setUp(void) { s_logged[0] = '\0'; s_log_calls = 0; s_fake_reason = ESP_RST_UNKNOWN; }
void tearDown(void) {}

/* ── Names ──────────────────────────────────────────────────────────────── */

void test_every_reason_has_a_distinct_name(void)
{
    /* Every enumerator ESP-IDF defines must map to a non-empty, unique name.
     * A duplicate would make two different faults indistinguishable in the
     * log — which is the whole point of the module. */
    const char *seen[ESP_RST_CPU_LOCKUP + 1];
    for (int r = ESP_RST_UNKNOWN; r <= ESP_RST_CPU_LOCKUP; r++) {
        const char *name = lamp_reset_reason_name((esp_reset_reason_t)r);
        TEST_ASSERT_NOT_NULL(name);
        TEST_ASSERT_TRUE_MESSAGE(strlen(name) > 0, "empty reset reason name");
        for (int p = ESP_RST_UNKNOWN; p < r; p++) {
            TEST_ASSERT_TRUE_MESSAGE(strcmp(seen[p], name) != 0,
                                     "duplicate reset reason name");
        }
        seen[r] = name;
    }
}

void test_known_names_are_stable(void)
{
    /* Pinned because the HIL detector greps for these exact strings. */
    TEST_ASSERT_EQUAL_STRING("POWERON",   lamp_reset_reason_name(ESP_RST_POWERON));
    TEST_ASSERT_EQUAL_STRING("SW",        lamp_reset_reason_name(ESP_RST_SW));
    TEST_ASSERT_EQUAL_STRING("PANIC",     lamp_reset_reason_name(ESP_RST_PANIC));
    TEST_ASSERT_EQUAL_STRING("TASK_WDT",  lamp_reset_reason_name(ESP_RST_TASK_WDT));
    TEST_ASSERT_EQUAL_STRING("INT_WDT",   lamp_reset_reason_name(ESP_RST_INT_WDT));
    TEST_ASSERT_EQUAL_STRING("BROWNOUT",  lamp_reset_reason_name(ESP_RST_BROWNOUT));
    TEST_ASSERT_EQUAL_STRING("CPU_LOCKUP", lamp_reset_reason_name(ESP_RST_CPU_LOCKUP));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN",   lamp_reset_reason_name(ESP_RST_UNKNOWN));
}

void test_out_of_range_reason_is_unknown_not_a_crash(void)
{
    /* A newer ESP-IDF may add enumerators. Reporting them as UNKNOWN is fine;
     * indexing off the end of a table is not. */
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", lamp_reset_reason_name((esp_reset_reason_t)999));
    TEST_ASSERT_EQUAL_STRING("UNKNOWN", lamp_reset_reason_name((esp_reset_reason_t)-1));
}

/* ── Fault classification ───────────────────────────────────────────────── */

void test_faults_are_faults(void)
{
    /* These can never be a deliberate act of the test suite: if one of these
     * ends a boot mid-run, the run is invalid and must go red. */
    TEST_ASSERT_TRUE(lamp_reset_is_fault(ESP_RST_PANIC));
    TEST_ASSERT_TRUE(lamp_reset_is_fault(ESP_RST_INT_WDT));
    TEST_ASSERT_TRUE(lamp_reset_is_fault(ESP_RST_TASK_WDT));
    TEST_ASSERT_TRUE(lamp_reset_is_fault(ESP_RST_WDT));
    TEST_ASSERT_TRUE(lamp_reset_is_fault(ESP_RST_BROWNOUT));
    TEST_ASSERT_TRUE(lamp_reset_is_fault(ESP_RST_CPU_LOCKUP));
    TEST_ASSERT_TRUE(lamp_reset_is_fault(ESP_RST_PWR_GLITCH));
    TEST_ASSERT_TRUE(lamp_reset_is_fault(ESP_RST_EFUSE));
}

void test_deliberate_resets_are_not_faults(void)
{
    /* The bench does all of these on purpose: PPPS power-cycles (POWERON),
     * reboot endpoints and OTA installs (SW), esptool (USB/JTAG). Flagging
     * them would make the detector cry wolf on every suite. */
    TEST_ASSERT_FALSE(lamp_reset_is_fault(ESP_RST_POWERON));
    TEST_ASSERT_FALSE(lamp_reset_is_fault(ESP_RST_SW));
    TEST_ASSERT_FALSE(lamp_reset_is_fault(ESP_RST_EXT));
    TEST_ASSERT_FALSE(lamp_reset_is_fault(ESP_RST_USB));
    TEST_ASSERT_FALSE(lamp_reset_is_fault(ESP_RST_JTAG));
    TEST_ASSERT_FALSE(lamp_reset_is_fault(ESP_RST_DEEPSLEEP));
}

void test_unknown_is_not_a_fault(void)
{
    /* UNKNOWN is suspicious, not proof. The harness reports it; only a
     * positively-identified fault fails the run. Treating it as a fault would
     * make any ESP-IDF gap a spurious red. */
    TEST_ASSERT_FALSE(lamp_reset_is_fault(ESP_RST_UNKNOWN));
    TEST_ASSERT_FALSE(lamp_reset_is_fault((esp_reset_reason_t)999));
}

/* ── Reporting ──────────────────────────────────────────────────────────── */

void test_report_records_the_reason_to_the_event_log(void)
{
    /* The persistent record is the point: a serial capture lost to USB
     * re-enumeration can still be recovered with DUMP_LOG afterwards. */
    s_fake_reason = ESP_RST_POWERON;
    lamp_reset_reason_report();
    TEST_ASSERT_EQUAL_INT(1, s_log_calls);
    TEST_ASSERT_EQUAL_STRING("Reset reason: POWERON", s_logged);
}

void test_report_marks_a_fault_distinctly(void)
{
    /* A panic and a power cycle must not read the same in the log. */
    s_fake_reason = ESP_RST_TASK_WDT;
    lamp_reset_reason_report();
    TEST_ASSERT_EQUAL_INT(1, s_log_calls);
    TEST_ASSERT_EQUAL_STRING("Reset reason: TASK_WDT (FAULT)", s_logged);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_every_reason_has_a_distinct_name);
    RUN_TEST(test_known_names_are_stable);
    RUN_TEST(test_out_of_range_reason_is_unknown_not_a_crash);
    RUN_TEST(test_faults_are_faults);
    RUN_TEST(test_deliberate_resets_are_not_faults);
    RUN_TEST(test_unknown_is_not_a_fault);
    RUN_TEST(test_report_records_the_reason_to_the_event_log);
    RUN_TEST(test_report_marks_a_fault_distinctly);
    return UNITY_END();
}
