// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — NTC Glitch Filter (BUG-221)
 *
 * Pure logic; see thermal_filter.h for the defect history and design notes.
 * This file must stay free of ESP-IDF includes — the host suite compiles it
 * directly (firmware/tests/host/test_thermal_filter.c).
 */

#include "thermal_filter.h"

#define MEDIAN_MAX_SAMPLES 16

int thermal_filter_median_mv(const int *samples_mv, int n)
{
    if (n <= 0) return 0;
    if (n > MEDIAN_MAX_SAMPLES) n = MEDIAN_MAX_SAMPLES;

    /* Insertion sort a local copy — n is at most 12 in practice. The
       initializer exists for cppcheck: indices 0..n-1 are always written
       before the [n/2] read, but the ubuntu cppcheck cannot prove it. */
    int sorted[MEDIAN_MAX_SAMPLES] = {0};
    for (int i = 0; i < n; i++) {
        int v = samples_mv[i];
        int j = i;
        while (j > 0 && sorted[j - 1] > v) {
            sorted[j] = sorted[j - 1];
            j--;
        }
        sorted[j] = v;
    }

    /* Upper median for even n. With THERMAL_SAMPLES=12 this tolerates up to
       6 low-corrupt samples before the result moves; 7+ drag it to ~0,
       which is out-of-window and therefore handled by the guard, never
       converted into a fake temperature. */
    return sorted[n / 2];
}

thermal_verdict_t thermal_guard_step(thermal_guard_t *g, bool fault_raw,
                                     float temp_c, float emergency_temp_c)
{
    if (fault_raw) {
        /* A faulted poll says nothing about temperature — reset the
           emergency streak rather than let disjoint glitches accumulate. */
        g->emerg_streak = 0;
        g->fault_streak++;
        return (g->fault_streak >= THERMAL_GUARD_CONFIRM_POLLS)
                   ? THERMAL_VERDICT_FAULT
                   : THERMAL_VERDICT_HOLD;
    }

    g->fault_streak = 0;

    if (temp_c > emergency_temp_c) {
        g->emerg_streak++;
        return (g->emerg_streak >= THERMAL_GUARD_CONFIRM_POLLS)
                   ? THERMAL_VERDICT_EMERGENCY
                   : THERMAL_VERDICT_HOLD;
    }

    g->emerg_streak = 0;
    g->last_good_temp_c = temp_c;
    g->have_good = true;
    return THERMAL_VERDICT_USE_TEMP;
}

float thermal_guard_last_good(const thermal_guard_t *g)
{
    return g->have_good ? g->last_good_temp_c : 0.0f;
}
