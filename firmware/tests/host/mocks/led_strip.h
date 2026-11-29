// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock led_strip.h for host unit tests
 *
 * Provides the types needed by effects_engine.h without
 * the actual ESP-IDF LED strip implementation.
 *
 * By default every entry point is a no-op, which is all most suites need.
 *
 * BUG-164: define LED_STRIP_MOCK_RECORD before including this header to turn
 * the mock into a recorder — every set_pixel / refresh / clear is appended to
 * an op log, and the test's own vTaskDelay() calls led_mock_record_delay() to
 * interleave virtual time. That lets a host test drive the REAL, shipped
 * animation function and assert the exact frame sequence it emits, with no
 * production code change and no hardware.
 *
 * Recording state is file-static, so only include this with the macro set in a
 * single-translation-unit test.
 */

#pragma once

#include <stdint.h>

typedef void *led_strip_handle_t;

#ifdef LED_STRIP_MOCK_RECORD

#include <stdbool.h>
#include <string.h>

typedef enum {
    LED_MOCK_SET = 0,   /**< led_strip_set_pixel_rgbw() */
    LED_MOCK_REFRESH,   /**< led_strip_refresh() */
    LED_MOCK_CLEAR,     /**< led_strip_clear() */
    LED_MOCK_DELAY,     /**< a vTaskDelay(), recorded by the test's own stub */
} led_mock_kind_t;

typedef struct {
    led_mock_kind_t kind;
    int             index;      /**< LED_MOCK_SET: pixel index */
    uint8_t         r, g, b, w; /**< LED_MOCK_SET: colour written */
    uint32_t        ms;         /**< LED_MOCK_DELAY: milliseconds requested */
    uint32_t        t_ms;       /**< virtual time when the op was recorded */
} led_mock_op_t;

/* The celebration wipe emits ~4 ops per LED over 4 phases; 512 is comfortable
 * headroom for an 11-LED ring and still catches a runaway loop. */
#define LED_MOCK_MAX_OPS 512

static led_mock_op_t s_led_mock_ops[LED_MOCK_MAX_OPS];
static int          s_led_mock_count    = 0;
static uint32_t     s_led_mock_time_ms  = 0;
static bool         s_led_mock_overflow = false;

static inline void led_mock_reset(void)
{
    memset(s_led_mock_ops, 0, sizeof(s_led_mock_ops));
    s_led_mock_count    = 0;
    s_led_mock_time_ms  = 0;
    s_led_mock_overflow = false;
}

static inline led_mock_op_t *led_mock_push(led_mock_kind_t kind)
{
    if (s_led_mock_count >= LED_MOCK_MAX_OPS) {
        s_led_mock_overflow = true;
        /* Keep returning the last slot so callers never write out of bounds;
         * the overflow flag is what a test asserts on. */
        return &s_led_mock_ops[LED_MOCK_MAX_OPS - 1];
    }
    led_mock_op_t *op = &s_led_mock_ops[s_led_mock_count++];
    memset(op, 0, sizeof(*op));
    op->kind = kind;
    op->t_ms = s_led_mock_time_ms;
    return op;
}

/** Advance virtual time. Call from the test's vTaskDelay() stub. */
static inline void led_mock_record_delay(uint32_t ms)
{
    led_mock_op_t *op = led_mock_push(LED_MOCK_DELAY);
    op->ms = ms;
    s_led_mock_time_ms += ms;
}

static inline int led_mock_count(void)       { return s_led_mock_count; }
static inline uint32_t led_mock_elapsed(void) { return s_led_mock_time_ms; }
static inline bool led_mock_overflowed(void) { return s_led_mock_overflow; }
static inline const led_mock_op_t *led_mock_op(int i)
{
    if (i < 0 || i >= s_led_mock_count) return 0;
    return &s_led_mock_ops[i];
}

/** Index of the nth (0-based) op of a given kind, or -1. */
static inline int led_mock_nth(led_mock_kind_t kind, int n)
{
    for (int i = 0; i < s_led_mock_count; i++) {
        if (s_led_mock_ops[i].kind == kind && n-- == 0) return i;
    }
    return -1;
}

static inline int led_strip_set_pixel_rgbw(led_strip_handle_t h, int i,
                                           uint8_t r, uint8_t g, uint8_t b, uint8_t w)
{
    (void)h;
    led_mock_op_t *op = led_mock_push(LED_MOCK_SET);
    op->index = i;
    op->r = r; op->g = g; op->b = b; op->w = w;
    return 0;
}

static inline int led_strip_refresh(led_strip_handle_t h)
{
    (void)h;
    led_mock_push(LED_MOCK_REFRESH);
    return 0;
}

static inline int led_strip_clear(led_strip_handle_t h)
{
    (void)h;
    led_mock_push(LED_MOCK_CLEAR);
    return 0;
}

#else /* !LED_STRIP_MOCK_RECORD — plain no-op mock */

static inline int led_strip_set_pixel_rgbw(led_strip_handle_t h, int i,
                                           uint8_t r, uint8_t g, uint8_t b, uint8_t w)
{
    (void)h; (void)i; (void)r; (void)g; (void)b; (void)w;
    return 0;
}

static inline int led_strip_refresh(led_strip_handle_t h) { (void)h; return 0; }
static inline int led_strip_clear(led_strip_handle_t h) { (void)h; return 0; }

#endif /* LED_STRIP_MOCK_RECORD */
