// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Color Math Unit Tests (Unity)
 *
 * Migrated from firmware/shared/test_color_math.c (ad-hoc macros) to
 * the Unity test framework for JUnit XML output and CI integration.
 *
 * Run via: cd firmware/tests/host/build && ctest
 */

#include "unity.h"
#include "color_math.h"

/* =========================================================================
 * Setup / Teardown
 * ========================================================================= */

void setUp(void) {}
void tearDown(void) {}

/* =========================================================================
 * Mired → RGBW Tests
 * ========================================================================= */

void test_mired_warmest_333_is_pure_ww(void)
{
    rgbw_color_t c = color_math_mired_to_rgbw(333);
    TEST_ASSERT_EQUAL_UINT8(0, c.r);
    TEST_ASSERT_EQUAL_UINT8(0, c.g);
    TEST_ASSERT_EQUAL_UINT8(0, c.b);
    TEST_ASSERT_EQUAL_UINT8(255, c.w);
}

void test_mired_coolest_153_is_pure_rgb_white(void)
{
    rgbw_color_t c = color_math_mired_to_rgbw(153);
    TEST_ASSERT_EQUAL_UINT8(255, c.r);
    TEST_ASSERT_EQUAL_UINT8(255, c.g);
    TEST_ASSERT_EQUAL_UINT8(255, c.b);
    TEST_ASSERT_EQUAL_UINT8(0, c.w);
}

void test_mired_midrange_243_has_blue_boost(void)
{
    rgbw_color_t c = color_math_mired_to_rgbw(243);
    /* RGB channels should be in mid-range */
    TEST_ASSERT_GREATER_OR_EQUAL(100, c.r);
    TEST_ASSERT_LESS_OR_EQUAL(180, c.r);
    TEST_ASSERT_GREATER_OR_EQUAL(100, c.g);
    TEST_ASSERT_LESS_OR_EQUAL(180, c.g);
    /* Blue should be at least as high as Red due to boost */
    TEST_ASSERT_GREATER_OR_EQUAL(c.r, c.b);
    /* White channel should be mid-range */
    TEST_ASSERT_GREATER_OR_EQUAL(80, c.w);
    TEST_ASSERT_LESS_OR_EQUAL(180, c.w);
}

void test_mired_clamp_high_500_matches_333(void)
{
    rgbw_color_t clamped = color_math_mired_to_rgbw(500);
    rgbw_color_t ref = color_math_mired_to_rgbw(333);
    TEST_ASSERT_EQUAL_UINT8(ref.r, clamped.r);
    TEST_ASSERT_EQUAL_UINT8(ref.g, clamped.g);
    TEST_ASSERT_EQUAL_UINT8(ref.b, clamped.b);
    TEST_ASSERT_EQUAL_UINT8(ref.w, clamped.w);
}

void test_mired_clamp_low_100_matches_153(void)
{
    rgbw_color_t clamped = color_math_mired_to_rgbw(100);
    rgbw_color_t ref = color_math_mired_to_rgbw(153);
    TEST_ASSERT_EQUAL_UINT8(ref.r, clamped.r);
    TEST_ASSERT_EQUAL_UINT8(ref.g, clamped.g);
    TEST_ASSERT_EQUAL_UINT8(ref.b, clamped.b);
    TEST_ASSERT_EQUAL_UINT8(ref.w, clamped.w);
}

/* =========================================================================
 * HSV → RGBW Tests
 * ========================================================================= */

void test_hsv_zero_saturation_is_rgb_white(void)
{
    rgbw_color_t c = color_math_hsv_to_rgbw(0, 0);
    TEST_ASSERT_EQUAL_UINT8(255, c.r);
    TEST_ASSERT_EQUAL_UINT8(255, c.g);
    TEST_ASSERT_EQUAL_UINT8(255, c.b);
    TEST_ASSERT_EQUAL_UINT8(0, c.w);
}

/* =========================================================================
 * CIE → RGBW Tests
 * ========================================================================= */

void test_cie_d65_white_point(void)
{
    rgbw_color_t c = color_math_cie_to_rgbw(0.3127f, 0.3290f, 1.0f);
    /* Should produce roughly balanced RGB */
    TEST_ASSERT_GREATER_OR_EQUAL(200, c.r);
    TEST_ASSERT_LESS_OR_EQUAL(255, c.r);
    TEST_ASSERT_GREATER_OR_EQUAL(200, c.g);
    TEST_ASSERT_LESS_OR_EQUAL(255, c.g);
    TEST_ASSERT_GREATER_OR_EQUAL(200, c.b);
    TEST_ASSERT_LESS_OR_EQUAL(255, c.b);
    TEST_ASSERT_EQUAL_UINT8(0, c.w);
}

void test_cie_w_channel_always_zero(void)
{
    /* CIE XY is Color Mode only — W must always be zero regardless of input */
    float points[][3] = {
        {0.3127f, 0.3290f, 1.0f},   /* D65 */
        {0.64f,   0.33f,   1.0f},   /* Red-ish */
        {0.30f,   0.60f,   0.5f},   /* Green-ish */
        {0.15f,   0.06f,   0.8f},   /* Blue-ish */
    };
    int n = sizeof(points) / sizeof(points[0]);
    for (int i = 0; i < n; i++) {
        rgbw_color_t c = color_math_cie_to_rgbw(points[i][0], points[i][1], points[i][2]);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, c.w, "CIE W channel must always be 0");
    }
}

/* =========================================================================
 * RGBW → Mired round-trip
 * ========================================================================= */

void test_rgbw_to_mired_roundtrip_warmest(void)
{
    rgbw_color_t c = color_math_mired_to_rgbw(333);
    uint16_t recovered = color_math_rgbw_to_mired(&c);
    TEST_ASSERT_EQUAL_UINT16(333, recovered);
}

void test_rgbw_to_mired_roundtrip_coolest(void)
{
    rgbw_color_t c = color_math_mired_to_rgbw(153);
    uint16_t recovered = color_math_rgbw_to_mired(&c);
    TEST_ASSERT_EQUAL_UINT16(153, recovered);
}

void test_rgbw_to_mired_roundtrip_midrange(void)
{
    rgbw_color_t c = color_math_mired_to_rgbw(243);
    uint16_t recovered = color_math_rgbw_to_mired(&c);
    /* Allow ±1 mired due to integer rounding */
    TEST_ASSERT_INT_WITHIN(1, 243, recovered);
}

/* =========================================================================
 * UI Mode Inference Tests (REQ §3.2.1 Point 1)
 *
 * These pin the rule that HIL test CW-04 exercises on real hardware. Before
 * this existed, the only coverage of the inference was that device test —
 * so PR #130 could change the rule and not find out until the change had
 * already merged to develop and the board disagreed.
 * ========================================================================= */

void test_white_mode_stored_mireds_is_white(void)
{
    /* White chosen via the temperature slider: mireds set, so White
     * regardless of what the crossfade rendered into the RGB channels. */
    rgbw_color_t c = color_math_mired_to_rgbw(243);
    TEST_ASSERT_TRUE(color_math_is_white_mode(&c, 243));
}

void test_white_mode_white_only_is_white(void)
{
    /* The "Warm White" factory preset and a raw POST of [0,0,0,255] both
     * land here with mireds == 0. This is the exact state CW-04 sends. */
    rgbw_color_t c = {0, 0, 0, 255};
    TEST_ASSERT_TRUE(color_math_is_white_mode(&c, 0));
}

void test_white_mode_dim_white_only_is_white(void)
{
    /* Any lit W with dark RGB counts — not just full scale. */
    rgbw_color_t c = {0, 0, 0, 1};
    TEST_ASSERT_TRUE(color_math_is_white_mode(&c, 0));
}

void test_white_mode_saturated_colors_are_color(void)
{
    rgbw_color_t red   = {255, 0, 0, 0};
    rgbw_color_t green = {0, 255, 0, 0};
    rgbw_color_t blue  = {0, 0, 255, 0};
    TEST_ASSERT_FALSE(color_math_is_white_mode(&red, 0));
    TEST_ASSERT_FALSE(color_math_is_white_mode(&green, 0));
    TEST_ASSERT_FALSE(color_math_is_white_mode(&blue, 0));
}

void test_white_mode_rgb_plus_w_mixture_is_color(void)
{
    /* §3.2.1 Point 3 lets the effects engine mix RGB with the WW die
     * (the Candle effect). A lit RGB channel means Color, W notwithstanding.
     * This is CW-04's "mixed" case. */
    rgbw_color_t c = {100, 100, 0, 50};
    TEST_ASSERT_FALSE(color_math_is_white_mode(&c, 0));
}

void test_white_mode_all_channels_dark_is_color(void)
{
    /* Nothing lit at all (e.g. the Color Cycle preset's color1) is not a
     * white state — there is no white output to represent. */
    rgbw_color_t c = {0, 0, 0, 0};
    TEST_ASSERT_FALSE(color_math_is_white_mode(&c, 0));
}

void test_white_mode_warmest_preset_shape_round_trips(void)
{
    /* 333 mireds renders to pure WW, so a state that lost its mireds still
     * infers White and rgbw_to_mired recovers the temperature the UI shows. */
    rgbw_color_t c = color_math_mired_to_rgbw(CT_MIRED_MAX);
    TEST_ASSERT_TRUE(color_math_is_white_mode(&c, 0));
    TEST_ASSERT_EQUAL_UINT16(CT_MIRED_MAX, color_math_rgbw_to_mired(&c));
}

void test_white_mode_coolest_without_mireds_is_color(void)
{
    /* KNOWN LIMITATION, pinned deliberately rather than asserted as correct.
     *
     * 153 mireds renders to RGB-mixed cool white with W == 0, so the
     * white-only heuristic cannot recognise it. A cool-white state that
     * reaches the UI without stored mireds is reported as Color.
     *
     * This is far milder than the warm case PR #130 fixed: the swatch shows
     * white (255,255,255) rather than black, so the lamp and the UI still
     * agree on the colour — it is only filed under the wrong tab. Every
     * in-tree path that produces cool white sets mireds, so nothing hits
     * this today. If a cool-white preset is ever added to factory_presets[],
     * it must set .mireds or this test will start describing a real bug. */
    rgbw_color_t c = color_math_mired_to_rgbw(CT_MIRED_MIN);
    TEST_ASSERT_EQUAL_UINT8(0, c.w);
    TEST_ASSERT_FALSE(color_math_is_white_mode(&c, 0));
}

/* =========================================================================
 * Main — Unity test runner
 * ========================================================================= */

int main(void)
{
    UNITY_BEGIN();

    /* Mired → RGBW */
    RUN_TEST(test_mired_warmest_333_is_pure_ww);
    RUN_TEST(test_mired_coolest_153_is_pure_rgb_white);
    RUN_TEST(test_mired_midrange_243_has_blue_boost);
    RUN_TEST(test_mired_clamp_high_500_matches_333);
    RUN_TEST(test_mired_clamp_low_100_matches_153);

    /* HSV → RGBW */
    RUN_TEST(test_hsv_zero_saturation_is_rgb_white);

    /* CIE → RGBW */
    RUN_TEST(test_cie_d65_white_point);
    RUN_TEST(test_cie_w_channel_always_zero);

    /* Round-trip */
    RUN_TEST(test_rgbw_to_mired_roundtrip_warmest);
    RUN_TEST(test_rgbw_to_mired_roundtrip_coolest);
    RUN_TEST(test_rgbw_to_mired_roundtrip_midrange);

    /* UI mode inference (REQ §3.2.1 Point 1) */
    RUN_TEST(test_white_mode_stored_mireds_is_white);
    RUN_TEST(test_white_mode_white_only_is_white);
    RUN_TEST(test_white_mode_dim_white_only_is_white);
    RUN_TEST(test_white_mode_saturated_colors_are_color);
    RUN_TEST(test_white_mode_rgb_plus_w_mixture_is_color);
    RUN_TEST(test_white_mode_all_channels_dark_is_color);
    RUN_TEST(test_white_mode_warmest_preset_shape_round_trips);
    RUN_TEST(test_white_mode_coolest_without_mireds_is_color);

    return UNITY_END();
}
