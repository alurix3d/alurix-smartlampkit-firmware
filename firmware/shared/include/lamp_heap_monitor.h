// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Heap monitor (BUG-28)
 *
 * A low-priority task samples free heap every LAMP_HEAP_MONITOR_PERIOD_MS.
 * The first sample below LAMP_HEAP_LOW_BYTES logs a warning (ESP_LOGW plus
 * one event-log line); nothing more is logged until the heap climbs back
 * above LAMP_HEAP_RECOVER_BYTES, when a recovery line is written and the
 * warning re-arms. The hysteresis gap keeps a heap hovering around the
 * threshold from flooding the 2 KB event-log ring.
 *
 * The decision (lamp_heap_monitor_eval) is a pure function over the sample
 * so it is host-tested; the task and the logging are the thin ESP-IDF half.
 * Zigbee had a one-shot inline version of this check in its temperature
 * report callback; that is replaced by this module.
 *
 * Test API (CONFIG_SMARTLAMP_TEST_API only): TEST:ALLOC_HEAP <bytes> pins
 * that many bytes and TEST:FREE_HEAP releases them all, so the on-device
 * suite can drive the heap below the threshold and back (GAP-39). Both
 * commands take a sample immediately, so the event log shows the transition
 * without waiting for the next period.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sdkconfig.h"  /* CONFIG_SMARTLAMP_TEST_API gates the pressure hooks */

#ifdef __cplusplus
extern "C" {
#endif

#define LAMP_HEAP_LOW_BYTES         (20u * 1024u)  /**< warn below this */
#define LAMP_HEAP_RECOVER_BYTES     (24u * 1024u)  /**< re-arm above this */
#define LAMP_HEAP_MONITOR_PERIOD_MS 30000u

typedef struct {
    bool     low;       /**< currently in the warned (low) state */
    uint32_t min_free;  /**< lowest sample seen since start (0 = none yet) */
    uint32_t last_free; /**< the most recent sample (0 = none yet) */
} lamp_heap_monitor_state_t;

typedef enum {
    LAMP_HEAP_EVENT_NONE = 0,   /**< no state change */
    LAMP_HEAP_EVENT_LOW,        /**< just crossed below the low threshold */
    LAMP_HEAP_EVENT_RECOVERED,  /**< was low, now back above the recover mark */
} lamp_heap_event_t;

/**
 * Fold one free-heap sample into the state. Pure: no I/O, no logging.
 * @return the transition this sample caused, if any.
 */
lamp_heap_event_t lamp_heap_monitor_eval(lamp_heap_monitor_state_t *st,
                                         uint32_t free_bytes);

/** Start the periodic sampling task. Idempotent. */
void lamp_heap_monitor_start(void);

/** Take one sample now: eval + log. The task calls this; so do the test hooks. */
void lamp_heap_monitor_poll(void);

/** Lowest free-heap sample observed since boot (0 before the first sample). */
uint32_t lamp_heap_monitor_min_free(void);

/**
 * The monitor's own view, for the TEST:*HEAP console replies (BUG-369).
 *
 * A caller that wants to know whether the warning fired must ask the monitor,
 * not read the heap again: free heap on a live Wi-Fi image moves by more than
 * the test's margin between two readings, so a fresh esp_get_free_heap_size()
 * below the line does not mean the monitor ever sampled below it. These
 * report the sample the last decision was made on, and the decision.
 */
bool     lamp_heap_monitor_is_low(void);
uint32_t lamp_heap_monitor_last_free(void);

#if CONFIG_SMARTLAMP_TEST_API
/** Pin `bytes` of heap (kept until lamp_heap_monitor_test_free). */
bool lamp_heap_monitor_test_alloc(size_t bytes);
/** Release everything pinned by lamp_heap_monitor_test_alloc(). */
void lamp_heap_monitor_test_free(void);
#endif

#ifdef __cplusplus
}
#endif
