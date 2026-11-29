// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — NTC Glitch Filter (BUG-221)
 *
 * Pure logic (no ESP-IDF dependencies) backing the thermal manager's defence
 * against transient ADC glitches. Kept free of hardware includes so the host
 * suite compiles this file directly (firmware/tests/host/test_thermal_filter.c).
 *
 * Background: on HIL run 31724898613 a burst of ~0-raw ADC samples (returned
 * with ESP_OK) averaged into either an in-window ~86 mV → reported as 137°C
 * (ZB-11), or an all-zero average → thermistor-fault classification and a
 * published 0.0°C (ZB-52). A single such poll also cleared the 80°C emergency
 * bar — one corrupted 2-second sample could black out a healthy lamp.
 *
 * Defence, in two layers:
 *   1. Combine a poll's samples by MEDIAN (thermal_filter_median_mv) — a
 *      minority of corrupt samples cannot move the result into the fake-hot
 *      zone; a majority-corrupt poll lands out-of-window and is handled by 2.
 *   2. Require extremes to persist THERMAL_GUARD_CONFIRM_POLLS consecutive
 *      polls before acting (thermal_guard_step). Real thermal mass moves on
 *      minute scales (REQ §4.2), so the added ~one-poll latency on a genuine
 *      fault or overheat is negligible; a single-poll glitch becomes inert.
 */

#ifndef THERMAL_FILTER_H
#define THERMAL_FILTER_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Consecutive polls an extreme (fault or over-limit temperature) must
 *  persist before the thermal manager acts on it. At THERMAL_POLL_MS=2000
 *  this confirms a genuine extreme within ~4 s — inside the 5 s budgets the
 *  ZB-53/ZB-54 acceptance tests allow — while a one-poll glitch is held. */
#define THERMAL_GUARD_CONFIRM_POLLS 2

/** What the thermal task should do with the current poll. */
typedef enum {
    THERMAL_VERDICT_USE_TEMP,   /**< Healthy reading — publish it, run throttle math */
    THERMAL_VERDICT_HOLD,       /**< Unconfirmed extreme — keep prior state, skip poll */
    THERMAL_VERDICT_FAULT,      /**< Confirmed thermistor fault — cap at 75% */
    THERMAL_VERDICT_EMERGENCY,  /**< Confirmed over-limit temperature — cap 0 */
} thermal_verdict_t;

/** Debounce state. Zero-initialise; no constructor needed. */
typedef struct {
    int   fault_streak;      /**< Consecutive faulted polls seen */
    int   emerg_streak;      /**< Consecutive over-limit polls seen */
    bool  have_good;         /**< last_good_temp_c holds a real reading */
    float last_good_temp_c;  /**< Most recent healthy temperature */
} thermal_guard_t;

/** Median of `n` millivolt samples (n >= 1; capped internally at 16, the
 *  poll never takes more than THERMAL_SAMPLES=12). Does not modify input. */
int thermal_filter_median_mv(const int *samples_mv, int n);

/** Advance the guard by one poll.
 *
 *  @param g                zero-initialised state, owned by the caller
 *  @param fault_raw        this poll's median classified out-of-window
 *  @param temp_c           this poll's converted temperature (ignored when
 *                          fault_raw is true)
 *  @param emergency_temp_c the hard limit (THERMAL_EMERGENCY_TEMP)
 */
thermal_verdict_t thermal_guard_step(thermal_guard_t *g, bool fault_raw,
                                     float temp_c, float emergency_temp_c);

/** Last healthy temperature seen, or 0.0f before any healthy poll. */
float thermal_guard_last_good(const thermal_guard_t *g);

#ifdef __cplusplus
}
#endif

#endif /* THERMAL_FILTER_H */
