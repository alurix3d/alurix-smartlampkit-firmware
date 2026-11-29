// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — NTC Glitch Filter Unit Tests (BUG-221)
 *
 * Compiles the REAL firmware/shared/src/thermal_filter.c (pure C, no ESP-IDF
 * dependencies — same pattern as test_event_log_cmds) and unit-tests both
 * halves of the glitch defence:
 *
 *   1. thermal_filter_median_mv() — a poll's samples are combined by MEDIAN,
 *      not mean. The mean is what turned a burst of ~0-raw ADC reads into an
 *      in-window ~86 mV average, which Steinhart-Hart converts to ~137°C
 *      (ZB-11's 137.138°C on develop HIL run 31724898613).
 *
 *   2. thermal_guard_step() — extremes must persist for
 *      THERMAL_GUARD_CONFIRM_POLLS consecutive polls before the manager acts.
 *      A single faulted poll no longer publishes temp=0.0 and cap=75%
 *      (ZB-52's [46.9, 0.0, 46.5, 46.3]); a single >80°C poll no longer
 *      triggers the emergency blackout.
 *
 * REQ §4.2: 80°C is the hard cutoff; out-of-bounds ADC readings indicate a
 * broken thermistor and cap brightness at 75%. Both reactions are kept —
 * they just require two consecutive polls (~4 s), which is negligible
 * against the minutes-scale ramps of real thermal mass but inert against
 * single-sample glitches.
 */

#include "unity.h"
#include "thermal_filter.h"
#include "thermal_manager.h"
#include <math.h>

void setUp(void) {}
void tearDown(void) {}

/* Healthy room-temperature divider output (~46.5°C measured on the bench). */
#define HEALTHY_MV 960

/* =========================================================================
 * Median
 * ========================================================================= */

static void test_median_all_healthy_matches_input(void)
{
    int s[12];
    for (int i = 0; i < 12; i++) s[i] = HEALTHY_MV + (i - 6); /* small noise */
    int m = thermal_filter_median_mv(s, 12);
    TEST_ASSERT_INT_WITHIN(6, HEALTHY_MV, m);
}

static void test_median_survives_minority_zero_burst(void)
{
    /* 5 of 12 samples corrupt to raw≈0 — the median must stay healthy.
       The old mean landed at ~560 mV (wrong but in-band); worse bursts put
       it at ~86 mV → 137°C. */
    int s[12] = {0, 0, 0, 0, 0,
                 HEALTHY_MV, HEALTHY_MV, HEALTHY_MV, HEALTHY_MV,
                 HEALTHY_MV, HEALTHY_MV, HEALTHY_MV};
    int m = thermal_filter_median_mv(s, 12);
    TEST_ASSERT_EQUAL_INT(HEALTHY_MV, m);
}

static void test_median_majority_zero_burst_lands_out_of_window(void)
{
    /* 11 of 12 samples corrupt (the reconstructed ZB-11 burst). The mean
       was ~80 mV — inside the fault window, converting to ~137°C. The
       median must land at ~0, BELOW the low fault threshold, so the poll
       classifies as a (debounced) fault instead of a fake temperature. */
    int s[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, HEALTHY_MV};
    int m = thermal_filter_median_mv(s, 12);
    TEST_ASSERT_LESS_THAN_INT(THERMAL_FAULT_LOW_MV, m);
}

static void test_median_single_corrupt_sample_is_invisible(void)
{
    int s[12] = {0,
                 HEALTHY_MV, HEALTHY_MV, HEALTHY_MV, HEALTHY_MV,
                 HEALTHY_MV, HEALTHY_MV, HEALTHY_MV, HEALTHY_MV,
                 HEALTHY_MV, HEALTHY_MV, HEALTHY_MV};
    TEST_ASSERT_EQUAL_INT(HEALTHY_MV, thermal_filter_median_mv(s, 12));
}

static void test_median_handles_single_sample(void)
{
    int s[1] = {HEALTHY_MV};
    TEST_ASSERT_EQUAL_INT(HEALTHY_MV, thermal_filter_median_mv(s, 1));
}

/* =========================================================================
 * Guard: fault debounce (ZB-52's 0.0 sample, as a unit test)
 * ========================================================================= */

static void test_guard_single_fault_poll_holds_last_good(void)
{
    thermal_guard_t g = {0};

    TEST_ASSERT_EQUAL(THERMAL_VERDICT_USE_TEMP,
                      thermal_guard_step(&g, false, 46.9f, THERMAL_EMERGENCY_TEMP));

    /* One glitchy poll classifies as fault — must HOLD, not act. */
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                      thermal_guard_step(&g, true, 0.0f, THERMAL_EMERGENCY_TEMP));
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 46.9f, thermal_guard_last_good(&g));

    /* Next healthy poll: back to normal, streak reset. */
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_USE_TEMP,
                      thermal_guard_step(&g, false, 46.5f, THERMAL_EMERGENCY_TEMP));
}

static void test_guard_persistent_fault_latches_on_confirm(void)
{
    thermal_guard_t g = {0};
    thermal_guard_step(&g, false, 25.0f, THERMAL_EMERGENCY_TEMP);

    /* Broken thermistor: every poll faults. Poll 1 holds, poll 2 latches. */
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                      thermal_guard_step(&g, true, 0.0f, THERMAL_EMERGENCY_TEMP));
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_FAULT,
                      thermal_guard_step(&g, true, 0.0f, THERMAL_EMERGENCY_TEMP));
    /* And stays latched while the fault persists. */
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_FAULT,
                      thermal_guard_step(&g, true, 0.0f, THERMAL_EMERGENCY_TEMP));
}

static void test_guard_fault_clears_immediately_on_healthy_poll(void)
{
    thermal_guard_t g = {0};
    thermal_guard_step(&g, true, 0.0f, THERMAL_EMERGENCY_TEMP);
    thermal_guard_step(&g, true, 0.0f, THERMAL_EMERGENCY_TEMP); /* latched */

    /* ZB-54: after TEST:CLEAR_ADC one healthy poll must clear the fault. */
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_USE_TEMP,
                      thermal_guard_step(&g, false, 24.0f, THERMAL_EMERGENCY_TEMP));
}

/* =========================================================================
 * Guard: emergency debounce (ZB-11's 137°C, as a unit test)
 * ========================================================================= */

static void test_guard_single_extreme_poll_no_emergency(void)
{
    thermal_guard_t g = {0};
    thermal_guard_step(&g, false, 46.9f, THERMAL_EMERGENCY_TEMP);

    /* The 137.138°C poll — one corrupted sample must NOT black out the lamp. */
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                      thermal_guard_step(&g, false, 137.1f, THERMAL_EMERGENCY_TEMP));
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 46.9f, thermal_guard_last_good(&g));

    TEST_ASSERT_EQUAL(THERMAL_VERDICT_USE_TEMP,
                      thermal_guard_step(&g, false, 46.5f, THERMAL_EMERGENCY_TEMP));
}

static void test_guard_persistent_overheat_confirms_on_second_poll(void)
{
    thermal_guard_t g = {0};
    thermal_guard_step(&g, false, 79.0f, THERMAL_EMERGENCY_TEMP);

    /* Genuine overheating persists: poll 1 holds, poll 2 acts. ≤2 s extra
       latency at a physical ramp rate of minutes per °C. */
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                      thermal_guard_step(&g, false, 81.0f, THERMAL_EMERGENCY_TEMP));
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_EMERGENCY,
                      thermal_guard_step(&g, false, 81.5f, THERMAL_EMERGENCY_TEMP));
    /* Still hot next poll → still emergency (per-poll re-assertion, as the
       pre-BUG-221 code behaved once over the limit). */
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_EMERGENCY,
                      thermal_guard_step(&g, false, 82.0f, THERMAL_EMERGENCY_TEMP));
}

static void test_guard_alternating_glitch_never_latches(void)
{
    /* extreme/healthy/extreme/healthy — a glitch signature, not physics.
       Neither the fault nor the emergency streak may ever reach confirm. */
    thermal_guard_t g = {0};
    for (int i = 0; i < 6; i++) {
        TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                          thermal_guard_step(&g, false, 137.1f, THERMAL_EMERGENCY_TEMP));
        TEST_ASSERT_EQUAL(THERMAL_VERDICT_USE_TEMP,
                          thermal_guard_step(&g, false, 46.5f, THERMAL_EMERGENCY_TEMP));
    }
}

static void test_guard_boot_straight_into_overheat_still_confirms(void)
{
    /* No last-good reading yet: a genuinely hot boot must still reach
       EMERGENCY on the confirm poll, not get stuck holding nothing. */
    thermal_guard_t g = {0};
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                      thermal_guard_step(&g, false, 85.0f, THERMAL_EMERGENCY_TEMP));
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_EMERGENCY,
                      thermal_guard_step(&g, false, 85.0f, THERMAL_EMERGENCY_TEMP));
}

static void test_guard_fault_and_emergency_streaks_are_independent(void)
{
    /* A faulted poll must not advance the emergency streak and vice versa. */
    thermal_guard_t g = {0};
    thermal_guard_step(&g, false, 46.9f, THERMAL_EMERGENCY_TEMP);

    TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                      thermal_guard_step(&g, false, 137.1f, THERMAL_EMERGENCY_TEMP));
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                      thermal_guard_step(&g, true, 0.0f, THERMAL_EMERGENCY_TEMP));
    /* Fault poll reset the emergency streak: another extreme is still HOLD. */
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                      thermal_guard_step(&g, false, 137.1f, THERMAL_EMERGENCY_TEMP));
}

static void test_guard_confirm_constant_sane(void)
{
    /* 1 would disable the debounce entirely; large values delay a genuine
       emergency. 2-3 is the intended band (POLL_MS=2000 → 4-6 s). */
    TEST_ASSERT_GREATER_OR_EQUAL_INT(2, THERMAL_GUARD_CONFIRM_POLLS);
    TEST_ASSERT_LESS_OR_EQUAL_INT(3, THERMAL_GUARD_CONFIRM_POLLS);
}

static void test_custom_threshold_clamped_below_emergency(void)
{
    /* SH-05: the API accepts 40-80 °C, but a target at the 80 °C emergency
     * cutoff means the throttle (temp > target) can only start where the
     * blackout already has. The applied target is capped at 75 °C. */
    TEST_ASSERT_LESS_THAN_FLOAT(THERMAL_EMERGENCY_TEMP, THERMAL_CUSTOM_MAX_TEMP);
    TEST_ASSERT_EQUAL_FLOAT(75.0f, THERMAL_CUSTOM_MAX_TEMP);

    float out = 0.0f;
    TEST_ASSERT_TRUE(thermal_clamp_custom_threshold(80.0f, &out));
    TEST_ASSERT_EQUAL_FLOAT(THERMAL_CUSTOM_MAX_TEMP, out);
    TEST_ASSERT_TRUE(thermal_clamp_custom_threshold(76.0f, &out));
    TEST_ASSERT_EQUAL_FLOAT(THERMAL_CUSTOM_MAX_TEMP, out);

    TEST_ASSERT_TRUE(thermal_clamp_custom_threshold(65.0f, &out));
    TEST_ASSERT_EQUAL_FLOAT(65.0f, out);
    TEST_ASSERT_TRUE(thermal_clamp_custom_threshold(40.0f, &out));
    TEST_ASSERT_EQUAL_FLOAT(40.0f, out);

    /* Out of range leaves the current target untouched. */
    out = 60.0f;
    TEST_ASSERT_FALSE(thermal_clamp_custom_threshold(39.0f, &out));
    TEST_ASSERT_FALSE(thermal_clamp_custom_threshold(81.0f, &out));
    TEST_ASSERT_FALSE(thermal_clamp_custom_threshold(NAN, &out));
    TEST_ASSERT_EQUAL_FLOAT(60.0f, out);
}

int main(void)
{
    UNITY_BEGIN();

    /* Median */
    RUN_TEST(test_median_all_healthy_matches_input);
    RUN_TEST(test_median_survives_minority_zero_burst);
    RUN_TEST(test_median_majority_zero_burst_lands_out_of_window);
    RUN_TEST(test_median_single_corrupt_sample_is_invisible);
    RUN_TEST(test_median_handles_single_sample);

    /* Fault debounce (ZB-52 regression class) */
    RUN_TEST(test_guard_single_fault_poll_holds_last_good);
    RUN_TEST(test_guard_persistent_fault_latches_on_confirm);
    RUN_TEST(test_guard_fault_clears_immediately_on_healthy_poll);

    /* Emergency debounce (ZB-11 regression class) */
    RUN_TEST(test_guard_single_extreme_poll_no_emergency);
    RUN_TEST(test_guard_persistent_overheat_confirms_on_second_poll);
    RUN_TEST(test_guard_alternating_glitch_never_latches);
    RUN_TEST(test_guard_boot_straight_into_overheat_still_confirms);
    RUN_TEST(test_guard_fault_and_emergency_streaks_are_independent);
    RUN_TEST(test_guard_confirm_constant_sane);
    RUN_TEST(test_custom_threshold_clamped_below_emergency);

    return UNITY_END();
}
