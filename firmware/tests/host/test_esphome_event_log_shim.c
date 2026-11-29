// SPDX-License-Identifier: GPL-3.0-only
/**
 * Host tests for the ESPHome event-log shim's drop counter (SH-19 follow-up,
 * PR #391 review low).
 *
 * The Dump Event Log button reports how many lines never reached the file.
 * The count missed every line written while the writer task was not up — out
 * of memory at boot, or a second caller racing the first one's start — so the
 * dump could say nothing was lost when lines were. (Its increment was also a
 * plain ++ from several tasks; that half is atomic now and not reproducible
 * single-threaded.)
 *
 * A start that failed is retried on the next line, and used to build a fresh
 * mutex and queue each time, leaking the last attempt's (PR #399 review): a
 * retry now reuses what the failed start built.
 *
 * The REAL firmware/esphome/lamp_event_log_shim.c is compiled in via
 * #include. Tasks never run here: xTaskCreate() only reports success or
 * failure, so nothing drains the queue.
 */

#include "unity.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* ── FreeRTOS surface the shim uses ─────────────────────────────────────── */

typedef int BaseType_t;
#define pdPASS  1
#define pdFAIL  0
#define pdTRUE  1
#define pdFALSE 0
#define pdMS_TO_TICKS(ms) (ms)

static BaseType_t s_task_create_result = pdPASS;
static BaseType_t xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack,
                              void *param, int prio, void *handle)
{
    (void)fn; (void)name; (void)stack; (void)param; (void)prio; (void)handle;
    return s_task_create_result;
}

/* A fixed-capacity FIFO standing in for the FreeRTOS queue. */
typedef struct {
    size_t         item_size, depth, count, head;
    unsigned char *buf;
} mock_queue_t;
typedef mock_queue_t *QueueHandle_t;

static int s_queues_created = 0;
static QueueHandle_t xQueueCreate(size_t depth, size_t item_size)
{
    s_queues_created++;
    mock_queue_t *q = calloc(1, sizeof(*q));
    if (!q) return NULL;
    q->item_size = item_size;
    q->depth = depth;
    q->buf = calloc(depth, item_size);
    return q;
}

static BaseType_t xQueueSend(QueueHandle_t q, const void *item, uint32_t ticks)
{
    (void)ticks;
    if (!q || q->count == q->depth) return pdFALSE;
    memcpy(q->buf + ((q->head + q->count) % q->depth) * q->item_size, item, q->item_size);
    q->count++;
    return pdTRUE;
}

static BaseType_t xQueueReceive(QueueHandle_t q, void *item, uint32_t ticks)
{
    (void)ticks;
    if (!q || q->count == 0) return pdFALSE;
    memcpy(item, q->buf + q->head * q->item_size, q->item_size);
    q->head = (q->head + 1) % q->depth;
    q->count--;
    return pdTRUE;
}

static BaseType_t xQueuePeek(QueueHandle_t q, void *item, uint32_t ticks)
{
    (void)ticks;
    if (!q || q->count == 0) return pdFALSE;
    memcpy(item, q->buf + q->head * q->item_size, q->item_size);
    return pdTRUE;
}

/* Counts mutexes built; the shim's own include of semphr.h is then a no-op. */
#include "freertos/semphr.h"
static int s_mutexes_created = 0;
static SemaphoreHandle_t counting_create_mutex(void)
{
    s_mutexes_created++;
    return xSemaphoreCreateMutex();
}
#define xSemaphoreCreateMutex counting_create_mutex

/* ── The module under test ──────────────────────────────────────────────── */

#include "lamp_event_log_shim.c"

void setUp(void) {}
void tearDown(void) {}

/* Runs first: the shim starts its writer once per boot, and a start that
 * succeeded is never retried. */
void test_a_failed_start_retries_without_building_again(void)
{
    s_task_create_result = pdFAIL;

    event_log_write("boot", "line %d", 1);
    event_log_write("boot", "line %d", 2);
    event_log_write("boot", "line %d", 3);

    TEST_ASSERT_EQUAL_INT(1, s_mutexes_created);
    TEST_ASSERT_EQUAL_INT(1, s_queues_created);
}

void test_lines_written_while_the_writer_cannot_start_are_counted(void)
{
    s_task_create_result = pdFAIL;
    uint32_t before = esphome_event_log_dropped();

    event_log_write("boot", "line %d", 1);
    event_log_write("boot", "line %d", 2);
    event_log_write("boot", "line %d", 3);

    TEST_ASSERT_EQUAL_UINT32(3, esphome_event_log_dropped() - before);
}

void test_lines_past_a_full_queue_are_counted(void)
{
    s_task_create_result = pdPASS;
    uint32_t before = esphome_event_log_dropped();

    /* Nothing drains the queue, so the first QUEUE_DEPTH lines fit. */
    for (int i = 0; i < QUEUE_DEPTH + 2; i++) {
        event_log_write("heap", "line %d", i);
    }

    TEST_ASSERT_EQUAL_UINT32(2, esphome_event_log_dropped() - before);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_failed_start_retries_without_building_again);
    RUN_TEST(test_lines_written_while_the_writer_cannot_start_are_counted);
    RUN_TEST(test_lines_past_a_full_queue_are_counted);
    return UNITY_END();
}
