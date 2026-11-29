// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Gamma LUT Unit Tests
 *
 * BUG-52: Verify the 256-entry s_gamma8 LUT from effects_engine.c
 * correctly implements a gamma 2.2 curve.
 *
 * Compiles the real effects_engine.c via #include so s_gamma8 is tested
 * directly from the production translation unit.
 */

#include "unity.h"
#include <math.h>
#include <stdint.h>
#include <stdbool.h>

#include "stubs/effects_engine_host.h"

void setUp(void) {}
void tearDown(void) {}

void test_gamma_lut_endpoints(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, s_gamma8[0]);
    TEST_ASSERT_EQUAL_UINT8(255, s_gamma8[255]);
}

void test_gamma_lut_monotonic(void)
{
    for (int i = 0; i < 255; i++) {
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(s_gamma8[i+1], s_gamma8[i]);
    }
}

void test_gamma_lut_matches_formula(void)
{
    for (int i = 0; i < 256; i++) {
        float expected = powf((float)i / 255.0f, 2.2f) * 255.0f;
        int expected_rounded = (int)roundf(expected);

        /* Account for rounding differences in different generators, allow +/- 1 */
        int diff = s_gamma8[i] - expected_rounded;
        if (diff < 0) diff = -diff;

        TEST_ASSERT_LESS_OR_EQUAL_INT(1, diff);
    }
}

void test_gamma_low_inputs_are_zero(void)
{
    /* Gamma 2.2 compresses the low end heavily. The first 15 inputs map to 0 */
    for (int i = 0; i < 15; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, s_gamma8[i]);
    }
}

void test_gamma_midpoint(void)
{
    /* 128^2.2 / 255^1.2 = ~55. Verifies we are using 2.2 and not 1.8 or 2.8 */
    TEST_ASSERT_INT_WITHIN(2, 55, s_gamma8[128]);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_gamma_lut_endpoints);
    RUN_TEST(test_gamma_lut_monotonic);
    RUN_TEST(test_gamma_lut_matches_formula);
    RUN_TEST(test_gamma_low_inputs_are_zero);
    RUN_TEST(test_gamma_midpoint);
    return UNITY_END();
}
