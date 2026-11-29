// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Heap monitor (BUG-28). See lamp_heap_monitor.h.
 *
 * Host-tested in firmware/tests/host/test_heap_monitor.c, which #includes
 * this file after shimming FreeRTOS, esp_system and event_log — so the
 * shipped hysteresis and logging run on the host exactly as on the board.
 */

#include "lamp_heap_monitor.h"
#include "event_log.h"

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdlib.h>

static const char *TAG = "heap_mon";

static lamp_heap_monitor_state_t s_state;
static bool s_started;

lamp_heap_event_t lamp_heap_monitor_eval(lamp_heap_monitor_state_t *st,
                                         uint32_t free_bytes)
{
    if (st == NULL) {
        return LAMP_HEAP_EVENT_NONE;
    }
    st->last_free = free_bytes;
    if (st->min_free == 0 || free_bytes < st->min_free) {
        st->min_free = free_bytes;
    }
    if (!st->low && free_bytes < LAMP_HEAP_LOW_BYTES) {
        st->low = true;
        return LAMP_HEAP_EVENT_LOW;
    }
    if (st->low && free_bytes > LAMP_HEAP_RECOVER_BYTES) {
        st->low = false;
        return LAMP_HEAP_EVENT_RECOVERED;
    }
    return LAMP_HEAP_EVENT_NONE;
}

void lamp_heap_monitor_poll(void)
{
    uint32_t free_bytes = (uint32_t)esp_get_free_heap_size();
    switch (lamp_heap_monitor_eval(&s_state, free_bytes)) {
    case LAMP_HEAP_EVENT_LOW:
        ESP_LOGW(TAG, "Free heap low: %u bytes (< %u)",
                 (unsigned)free_bytes, (unsigned)LAMP_HEAP_LOW_BYTES);
        event_log_write("heap", "Low heap warning: %u bytes free",
                        (unsigned)free_bytes);
        break;
    case LAMP_HEAP_EVENT_RECOVERED:
        ESP_LOGI(TAG, "Free heap recovered: %u bytes", (unsigned)free_bytes);
        event_log_write("heap", "Heap recovered: %u bytes free",
                        (unsigned)free_bytes);
        break;
    case LAMP_HEAP_EVENT_NONE:
    default:
        break;
    }
}

uint32_t lamp_heap_monitor_min_free(void)
{
    return s_state.min_free;
}

bool lamp_heap_monitor_is_low(void)
{
    return s_state.low;
}

uint32_t lamp_heap_monitor_last_free(void)
{
    return s_state.last_free;
}

static void heap_monitor_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(LAMP_HEAP_MONITOR_PERIOD_MS));
        lamp_heap_monitor_poll();
    }
}

void lamp_heap_monitor_start(void)
{
    if (s_started) {
        return;
    }
    /* 3 KB: ESP_LOGW + event_log_write (256-byte line + vsnprintf) need
     * headroom, especially in verbose bench builds. */
    if (xTaskCreate(heap_monitor_task, "heap_mon", 3072, NULL,
                    tskIDLE_PRIORITY + 1, NULL) == pdPASS) {
        s_started = true;
    } else {
        ESP_LOGW(TAG, "heap monitor task not started");
    }
}

#if CONFIG_SMARTLAMP_TEST_API
/* A small chain of pinned blocks: one malloc per TEST:ALLOC_HEAP call, so a
 * suite can step the heap down in stages and FREE_HEAP releases every stage. */
typedef struct pinned { struct pinned *next; } pinned_t;
static pinned_t *s_pinned;

bool lamp_heap_monitor_test_alloc(size_t bytes)
{
    if (bytes < sizeof(pinned_t)) {
        bytes = sizeof(pinned_t);
    }
    pinned_t *p = (pinned_t *)malloc(bytes);
    if (p == NULL) {
        ESP_LOGW(TAG, "[TEST] could not pin %u bytes", (unsigned)bytes);
        return false;
    }
    p->next = s_pinned;
    s_pinned = p;
    lamp_heap_monitor_poll();
    return true;
}

void lamp_heap_monitor_test_free(void)
{
    while (s_pinned != NULL) {
        pinned_t *next = s_pinned->next;
        free(s_pinned);
        s_pinned = next;
    }
    lamp_heap_monitor_poll();
}
#endif
