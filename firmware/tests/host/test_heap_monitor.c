// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Heap monitor tests (BUG-28)
 *
 * Compiles the REAL module via #include after shimming FreeRTOS, esp_system
 * and event_log, so the shipped hysteresis, the once-per-excursion logging
 * and the TEST:ALLOC_HEAP / TEST:FREE_HEAP hooks run on the host as they do
 * on the board. The 30 s task period is captured, not slept.
 *
 * GAP-39 (docs/testing-roadmap.md) asks for: inject heap pressure, see the
 * warning once, release, see it clear. The pure half of that is here; the
 * on-device half drives the same hooks over serial.
 */

#include "unity.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- Shims ---------------------------------------------------------- */

typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef unsigned long TickType_t;
typedef void *TaskHandle_t;
#define pdPASS 1
#define pdFAIL 0
#define tskIDLE_PRIORITY 0
#define pdMS_TO_TICKS(ms) (ms)
typedef void (*TaskFunc_t)(void *);

static int s_task_creates;
static BaseType_t s_task_result = pdPASS;
static unsigned long s_last_delay;
static char s_task_name[16];

static BaseType_t xTaskCreate(TaskFunc_t f, const char *name, uint32_t stack,
                              void *arg, UBaseType_t prio, TaskHandle_t *out)
{
    (void)f; (void)stack; (void)arg; (void)prio; (void)out;
    s_task_creates++;
    snprintf(s_task_name, sizeof(s_task_name), "%s", name);
    return s_task_result;
}
static void vTaskDelay(TickType_t t) { s_last_delay = t; }

static uint32_t s_fake_free = 100000;
static unsigned esp_get_free_heap_size(void) { return s_fake_free; }

static int  s_log_count;
static char s_log_tags[8][16];
static char s_log_msgs[8][96];
static void event_log_write(const char *tag, const char *fmt, ...)
{
    if (s_log_count < 8) {
        snprintf(s_log_tags[s_log_count], 16, "%s", tag);
        va_list ap; va_start(ap, fmt);
        vsnprintf(s_log_msgs[s_log_count], 96, fmt, ap);
        va_end(ap);
    }
    s_log_count++;
}

#define ESP_LOGW(tag, ...) do { (void)(tag); } while (0)
#define ESP_LOGI(tag, ...) do { (void)(tag); } while (0)

/* The module's includes resolve to the mocks; the shims above shadow the
 * functions it calls. */
#include "lamp_heap_monitor.c"

void setUp(void)
{
    memset(&s_state, 0, sizeof(s_state));
    s_started = false;
    s_task_creates = 0; s_task_result = pdPASS; s_last_delay = 0;
    s_fake_free = 100000; s_log_count = 0;
    lamp_heap_monitor_test_free();
    s_log_count = 0;
}
void tearDown(void) {}

/* ---- Pure evaluation ------------------------------------------------- */

static void test_healthy_heap_never_warns(void)
{
    lamp_heap_monitor_state_t st = {0};
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_NONE, lamp_heap_monitor_eval(&st, 200000));
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_NONE, lamp_heap_monitor_eval(&st, LAMP_HEAP_LOW_BYTES));
    TEST_ASSERT_FALSE(st.low);
}

static void test_crossing_below_20k_warns_exactly_once(void)
{
    lamp_heap_monitor_state_t st = {0};
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_LOW,  lamp_heap_monitor_eval(&st, 19000));
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_NONE, lamp_heap_monitor_eval(&st, 18000));
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_NONE, lamp_heap_monitor_eval(&st, 5000));
    TEST_ASSERT_TRUE(st.low);
}

static void test_hysteresis_holds_between_20k_and_24k(void)
{
    /* Hovering just above the low mark must not re-arm and re-fire. */
    lamp_heap_monitor_state_t st = {0};
    lamp_heap_monitor_eval(&st, 19000);
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_NONE, lamp_heap_monitor_eval(&st, 21000));
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_NONE, lamp_heap_monitor_eval(&st, LAMP_HEAP_RECOVER_BYTES));
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_NONE, lamp_heap_monitor_eval(&st, 19500));
    TEST_ASSERT_TRUE(st.low);
}

static void test_recovery_above_24k_clears_and_rearms(void)
{
    lamp_heap_monitor_state_t st = {0};
    lamp_heap_monitor_eval(&st, 19000);
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_RECOVERED, lamp_heap_monitor_eval(&st, 30000));
    TEST_ASSERT_FALSE(st.low);
    /* Re-armed: a second excursion warns again. */
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_LOW, lamp_heap_monitor_eval(&st, 19000));
}

static void test_tracks_minimum_free_seen(void)
{
    lamp_heap_monitor_state_t st = {0};
    lamp_heap_monitor_eval(&st, 50000);
    lamp_heap_monitor_eval(&st, 12000);
    lamp_heap_monitor_eval(&st, 80000);
    TEST_ASSERT_EQUAL_UINT32(12000, st.min_free);
}

static void test_null_state_is_harmless(void)
{
    TEST_ASSERT_EQUAL(LAMP_HEAP_EVENT_NONE, lamp_heap_monitor_eval(NULL, 100));
}

/* ---- Task + logging -------------------------------------------------- */

static void test_start_creates_one_task_with_the_30s_period(void)
{
    lamp_heap_monitor_start();
    lamp_heap_monitor_start();   /* idempotent */
    TEST_ASSERT_EQUAL_INT(1, s_task_creates);
    TEST_ASSERT_EQUAL_STRING("heap_mon", s_task_name);
    TEST_ASSERT_EQUAL_UINT(30000u, LAMP_HEAP_MONITOR_PERIOD_MS);
}

static void test_start_failure_is_retryable(void)
{
    s_task_result = pdFAIL;
    lamp_heap_monitor_start();
    s_task_result = pdPASS;
    lamp_heap_monitor_start();
    TEST_ASSERT_EQUAL_INT(2, s_task_creates);
}

static void test_poll_logs_low_once_then_recovery(void)
{
    s_fake_free = 15000;
    lamp_heap_monitor_poll();
    lamp_heap_monitor_poll();
    TEST_ASSERT_EQUAL_INT(1, s_log_count);
    TEST_ASSERT_EQUAL_STRING("heap", s_log_tags[0]);
    TEST_ASSERT_NOT_NULL(strstr(s_log_msgs[0], "Low heap"));
    TEST_ASSERT_NOT_NULL(strstr(s_log_msgs[0], "15000"));

    s_fake_free = 60000;
    lamp_heap_monitor_poll();
    TEST_ASSERT_EQUAL_INT(2, s_log_count);
    TEST_ASSERT_NOT_NULL(strstr(s_log_msgs[1], "recovered"));
    TEST_ASSERT_EQUAL_UINT32(15000, lamp_heap_monitor_min_free());
}

static void test_event_log_lines_carry_no_pii(void)
{
    /* §5 privacy rule: the lines are numbers and fixed words only. */
    s_fake_free = 1000; lamp_heap_monitor_poll();
    s_fake_free = 90000; lamp_heap_monitor_poll();
    for (int i = 0; i < s_log_count && i < 8; i++) {
        TEST_ASSERT_NULL(strchr(s_log_msgs[i], '@'));
        TEST_ASSERT_NULL(strstr(s_log_msgs[i], "192."));
    }
}

/* ---- TEST:ALLOC_HEAP / TEST:FREE_HEAP hooks ------------------------- */

static void test_alloc_pins_and_polls_free_releases_and_polls(void)
{
    /* The hooks sample immediately so the suite need not wait 30 s. Drive
     * the fake heap the way a real allocation would move it. */
    s_fake_free = 15000;
    TEST_ASSERT_TRUE(lamp_heap_monitor_test_alloc(4096));
    TEST_ASSERT_EQUAL_INT(1, s_log_count);          /* low logged on alloc */
    TEST_ASSERT_NOT_NULL(s_pinned);

    s_fake_free = 90000;
    lamp_heap_monitor_test_free();
    TEST_ASSERT_NULL(s_pinned);
    TEST_ASSERT_EQUAL_INT(2, s_log_count);          /* recovery on free */
}

/* ---- BUG-369: the console replies report the monitor's own view ------ */

static void test_state_accessors_follow_the_last_sample(void)
{
    /* CW-91 broke its pressure loop on a fresh heap reading and then asked
     * the log whether the monitor had warned. Those are two different
     * samples; the accessors exist so the test can ask the monitor itself.
     * They must track the last sample and the decision made on it — through
     * the hysteresis band, where a reading and the state disagree. */
    lamp_heap_monitor_state_t fresh = {0};
    TEST_ASSERT_EQUAL_UINT32(0, fresh.last_free);       /* none yet */
    lamp_heap_monitor_eval(&fresh, 30000);
    TEST_ASSERT_EQUAL_UINT32(30000, fresh.last_free);

    /* setUp's test_free() already sampled the module state at 100000. */
    TEST_ASSERT_FALSE(lamp_heap_monitor_is_low());
    TEST_ASSERT_EQUAL_UINT32(100000, lamp_heap_monitor_last_free());

    s_fake_free = 21000; lamp_heap_monitor_poll();
    TEST_ASSERT_FALSE(lamp_heap_monitor_is_low());
    TEST_ASSERT_EQUAL_UINT32(21000, lamp_heap_monitor_last_free());

    s_fake_free = 19796; lamp_heap_monitor_poll();
    TEST_ASSERT_TRUE(lamp_heap_monitor_is_low());
    TEST_ASSERT_EQUAL_UINT32(19796, lamp_heap_monitor_last_free());

    /* In the band: still low, and last_free is the reading that left it so. */
    s_fake_free = 22000; lamp_heap_monitor_poll();
    TEST_ASSERT_TRUE(lamp_heap_monitor_is_low());
    TEST_ASSERT_EQUAL_UINT32(22000, lamp_heap_monitor_last_free());

    s_fake_free = 244812; lamp_heap_monitor_poll();
    TEST_ASSERT_FALSE(lamp_heap_monitor_is_low());
    TEST_ASSERT_EQUAL_UINT32(244812, lamp_heap_monitor_last_free());
    TEST_ASSERT_EQUAL_INT(2, s_log_count);   /* one warning, one recovery */
}

static void test_hooks_leave_the_state_the_reply_reports(void)
{
    /* TEST:ALLOC_HEAP answers with last_free/is_low taken AFTER its sample;
     * TEST:FREE_HEAP likewise. The reply is the monitor's verdict on the pin. */
    s_fake_free = 19700;
    TEST_ASSERT_TRUE(lamp_heap_monitor_test_alloc(512));
    TEST_ASSERT_TRUE(lamp_heap_monitor_is_low());
    TEST_ASSERT_EQUAL_UINT32(19700, lamp_heap_monitor_last_free());

    s_fake_free = 90000;
    lamp_heap_monitor_test_free();
    TEST_ASSERT_FALSE(lamp_heap_monitor_is_low());
    TEST_ASSERT_EQUAL_UINT32(90000, lamp_heap_monitor_last_free());
}

static void test_alloc_chains_multiple_blocks_and_free_releases_all(void)
{
    TEST_ASSERT_TRUE(lamp_heap_monitor_test_alloc(1));   /* clamped up */
    TEST_ASSERT_TRUE(lamp_heap_monitor_test_alloc(2048));
    TEST_ASSERT_TRUE(lamp_heap_monitor_test_alloc(2048));
    int n = 0;
    for (pinned_t *p = s_pinned; p; p = p->next) n++;
    TEST_ASSERT_EQUAL_INT(3, n);
    lamp_heap_monitor_test_free();
    TEST_ASSERT_NULL(s_pinned);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_healthy_heap_never_warns);
    RUN_TEST(test_crossing_below_20k_warns_exactly_once);
    RUN_TEST(test_hysteresis_holds_between_20k_and_24k);
    RUN_TEST(test_recovery_above_24k_clears_and_rearms);
    RUN_TEST(test_tracks_minimum_free_seen);
    RUN_TEST(test_null_state_is_harmless);
    RUN_TEST(test_start_creates_one_task_with_the_30s_period);
    RUN_TEST(test_start_failure_is_retryable);
    RUN_TEST(test_poll_logs_low_once_then_recovery);
    RUN_TEST(test_event_log_lines_carry_no_pii);
    RUN_TEST(test_alloc_pins_and_polls_free_releases_and_polls);
    RUN_TEST(test_state_accessors_follow_the_last_sample);
    RUN_TEST(test_hooks_leave_the_state_the_reply_reports);
    RUN_TEST(test_alloc_chains_multiple_blocks_and_free_releases_all);
    return UNITY_END();
}
