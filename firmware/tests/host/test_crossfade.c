// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Cross-Fade & WW Boost Unit Tests
 *
 * BUG-59 & BUG-60: Tests the linear interpolation math for effect
 * transitions and the WW boost coefficient application in the real
 * effects_engine.c (both unit helpers and end-to-end render_frame()).
 */

#include "unity.h"
#include "color_math.h"
#include <stdint.h>
#include <stdbool.h>
#include <math.h>
#include <string.h>

#define CONFIG_SMARTLAMP_TEST_API 1

#include "stubs/effects_engine_host.h"

void setUp(void)
{
    effects_engine_host_reset();
}

void tearDown(void)
{
    effects_engine_host_reset();
}

/* =========================================================================
 * BUG-59: Cross-Fade Linear Interpolation (real fx_lerp_channel + render_frame)
 * ========================================================================= */

void test_lerp_at_start_equals_from(void)
{
    TEST_ASSERT_EQUAL_UINT8(10, fx_lerp_channel(10, 100, 0, 100));
}

void test_lerp_at_end_equals_to(void)
{
    TEST_ASSERT_EQUAL_UINT8(100, fx_lerp_channel(10, 100, 100, 100));
}

void test_lerp_midpoint(void)
{
    TEST_ASSERT_EQUAL_UINT8(55, fx_lerp_channel(10, 100, 50, 100));
}

void test_lerp_black_to_white(void)
{
    /* Interpolating a full pixel 0 -> 255 */
    uint8_t r = fx_lerp_channel(0, 255, 64, 255);
    TEST_ASSERT_EQUAL_UINT8(64, r);
}

void test_lerp_no_overshoot(void)
{
    /* Upwards */
    for (int i = 0; i <= 100; i++) {
        uint8_t v = fx_lerp_channel(50, 150, i, 100);
        TEST_ASSERT_GREATER_OR_EQUAL_UINT8(50, v);
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(150, v);
    }

    /* Downwards */
    for (int i = 0; i <= 100; i++) {
        uint8_t v = fx_lerp_channel(200, 50, i, 100);
        TEST_ASSERT_GREATER_OR_EQUAL_UINT8(50, v);
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(200, v);
    }
}

/* =========================================================================
 * BUG-60: WW Boost Compensation (real fx_apply_ww_boost + render_frame)
 * ========================================================================= */

void test_ww_boost_off_no_change(void)
{
    uint8_t r = 10, g = 20;
    fx_apply_ww_boost(&r, &g, 100, WW_BOOST_OFF, 255);
    TEST_ASSERT_EQUAL_UINT8(10, r);
    TEST_ASSERT_EQUAL_UINT8(20, g);
}

void test_ww_boost_low_coefficients(void)
{
    uint8_t r = 0, g = 0;
    fx_apply_ww_boost(&r, &g, 100, WW_BOOST_LOW, 255);
    TEST_ASSERT_EQUAL_UINT8(40, r);
    TEST_ASSERT_EQUAL_UINT8(28, g);
}

void test_ww_boost_medium_coefficients(void)
{
    uint8_t r = 0, g = 0;
    fx_apply_ww_boost(&r, &g, 100, WW_BOOST_MEDIUM, 255);
    TEST_ASSERT_EQUAL_UINT8(60, r);
    TEST_ASSERT_EQUAL_UINT8(42, g);
}

void test_ww_boost_high_coefficients(void)
{
    uint8_t r = 0, g = 0;
    fx_apply_ww_boost(&r, &g, 100, WW_BOOST_HIGH, 255);
    TEST_ASSERT_EQUAL_UINT8(85, r);
    TEST_ASSERT_EQUAL_UINT8(60, g);
}

void test_ww_boost_clamps_at_255(void)
{
    uint8_t r = 200, g = 200;
    /* Adding 85% of 255 to R (216) -> 416 -> should clamp to 255 */
    fx_apply_ww_boost(&r, &g, 255, WW_BOOST_HIGH, 255);
    TEST_ASSERT_EQUAL_UINT8(255, r);
    TEST_ASSERT_EQUAL_UINT8(255, g);
}

void test_ww_boost_inactive_below_full_brightness(void)
{
    /* Production effects_engine.c only applies WW boost when brightness == 255 */
    uint8_t r = 0, g = 0;
    fx_apply_ww_boost(&r, &g, 200, WW_BOOST_HIGH, 254);
    TEST_ASSERT_EQUAL_UINT8(0, r);
    TEST_ASSERT_EQUAL_UINT8(0, g);
}

void test_ww_boost_applied_by_render_frame_only_at_full_brightness(void)
{
    /* The helper above, through its call site: render_frame() must hand it
     * the frame brightness, so a warm-white frame gains RGB at 255 and none
     * at 254. */
    effects_engine_config_t cfg = {
        .led_strip  = (led_strip_handle_t)0xA1u,
        .num_leds   = 11,
        .boot_power = LAMP_BOOT_POWER_ON,
    };
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_init(&cfg));

    effects_state_t st;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_get_state(&st));
    st.on = true;
    st.effect = EFFECT_SOLID;
    st.color1 = COLOR_WHITE_WW;
    st.brightness = 255;
    st.ww_boost = WW_BOOST_HIGH;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state(&st));

    uint32_t frame = 0;
    rgbw_color_t out[11];
    render_frame(&frame);
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_get_output_pixels(out, 11));
    /* 255 * 0.85 -> 216 on R, 255 * 0.60 -> 153 on G (BUG-60 HIGH) */
    TEST_ASSERT_EQUAL_UINT8(s_gamma8[216], out[0].r);
    TEST_ASSERT_EQUAL_UINT8(s_gamma8[153], out[0].g);
    TEST_ASSERT_EQUAL_UINT8(0, out[0].b);
    TEST_ASSERT_EQUAL_UINT8(255, out[0].w);

    st.brightness = 254;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state(&st));
    render_frame(&frame);
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_get_output_pixels(out, 11));
    TEST_ASSERT_EQUAL_UINT8(0, out[0].r);
    TEST_ASSERT_EQUAL_UINT8(0, out[0].g);
}

/* =========================================================================
 * BUG-125: Output-path invariant behind effects_engine_get_output_pixels()
 *
 * Tests both the real s_gamma8[fx_lerp_channel(...)] invariant AND an actual
 * multi-frame transition driven through effects_engine_set_state_with_transition()
 * and render_frame().
 * ========================================================================= */

void test_gamma_of_lerp_stays_within_endpoint_frames(void)
{
    /* Fade endpoints matching CW-48: W channel at brightness 50 -> 255 */
    const uint8_t from = 50, to = 255;
    const uint8_t g_from = s_gamma8[from], g_to = s_gamma8[to];

    for (uint16_t elapsed = 0; elapsed <= 100; elapsed++) {
        uint8_t mid = fx_lerp_channel(from, to, elapsed, 100);
        uint8_t g_mid = s_gamma8[mid];
        TEST_ASSERT_GREATER_OR_EQUAL_UINT8(g_from, g_mid);
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(g_to, g_mid);
    }

    /* And strictly between at the sample point CW-48 uses (~1s of 3s):
     * the mid-fade frame must be distinguishable from both endpoints. */
    uint8_t third = fx_lerp_channel(from, to, 33, 100);
    TEST_ASSERT_GREATER_THAN_UINT8(g_from, s_gamma8[third]);
    TEST_ASSERT_LESS_THAN_UINT8(g_to, s_gamma8[third]);

    /* Also exercise the real render_frame() transition path end-to-end */
    effects_engine_config_t cfg = {
        .led_strip  = (led_strip_handle_t)0xA1u,
        .num_leds   = 11,
        .boot_power = LAMP_BOOT_POWER_ON,
    };
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_init(&cfg));

    effects_state_t st;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_get_state(&st));
    st.on = true;
    st.effect = EFFECT_SOLID;
    st.color1 = COLOR_WHITE_WW;
    st.brightness = from;
    st.ww_boost = WW_BOOST_OFF;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state(&st));

    uint32_t frame = 0;
    render_frame(&frame);
    rgbw_color_t out_start[11];
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_get_output_pixels(out_start, 11));
    TEST_ASSERT_EQUAL_UINT8(s_gamma8[fx_scale8(255, from)], out_start[0].w);

    /* Start a 300ms transition (~9 frames at 33ms/frame) to brightness=255 */
    st.brightness = to;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state_with_transition(&st, 300));

    /* Step to mid-transition (frame 4 of 9) */
    for (int f = 0; f < 5; f++) {
        render_frame(&frame);
    }
    rgbw_color_t out_mid[11];
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_get_output_pixels(out_mid, 11));
    TEST_ASSERT_GREATER_THAN_UINT8(out_start[0].w, out_mid[0].w);
    TEST_ASSERT_LESS_THAN_UINT8(255, out_mid[0].w);

    /* Step through remaining frames to completion */
    for (int f = 0; f < 10; f++) {
        render_frame(&frame);
    }
    rgbw_color_t out_end[11];
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_get_output_pixels(out_end, 11));
    TEST_ASSERT_EQUAL_UINT8(255, out_end[0].w);
}

void test_mired_crossfade_warm_to_cool(void)
{
    /* Test color_math.c: mireds_to_rgbw */
    rgbw_color_t warm = color_math_mired_to_rgbw(333); /* Warm */
    rgbw_color_t cool = color_math_mired_to_rgbw(153); /* Cool */

    TEST_ASSERT_GREATER_THAN_UINT8(cool.w, warm.w);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_lerp_at_start_equals_from);
    RUN_TEST(test_lerp_at_end_equals_to);
    RUN_TEST(test_lerp_midpoint);
    RUN_TEST(test_lerp_black_to_white);
    RUN_TEST(test_lerp_no_overshoot);
    RUN_TEST(test_ww_boost_off_no_change);
    RUN_TEST(test_ww_boost_low_coefficients);
    RUN_TEST(test_ww_boost_medium_coefficients);
    RUN_TEST(test_ww_boost_high_coefficients);
    RUN_TEST(test_ww_boost_clamps_at_255);
    RUN_TEST(test_ww_boost_inactive_below_full_brightness);
    RUN_TEST(test_ww_boost_applied_by_render_frame_only_at_full_brightness);
    RUN_TEST(test_gamma_of_lerp_stays_within_endpoint_frames);
    RUN_TEST(test_mired_crossfade_warm_to_cool);
    return UNITY_END();
}
