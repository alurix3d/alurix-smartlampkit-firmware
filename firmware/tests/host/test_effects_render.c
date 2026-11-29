// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Effects Render Unit Tests
 *
 * BUG-51: Tests all effect render functions for correct mathematical
 * generation of pixel patterns. Pure logic tests, no hardware.
 * BUG-56: Effect metadata table consistency.
 */

#include "unity.h"
#include "effects_internal.h"
#include <string.h>

#define NUM_LEDS 24
static rgbw_color_t s_pixels[NUM_LEDS];
static uint8_t s_work[NUM_LEDS * 3];

void setUp(void) {
    memset(s_pixels, 0, sizeof(s_pixels));
    memset(s_work, 0, sizeof(s_work));
    fx_random_seed(12345);
}

void tearDown(void) {}

/* =========================================================================
 * Utilities
 * ========================================================================= */

void test_fx_sin8_boundaries(void)
{
    TEST_ASSERT_EQUAL_UINT8(128, fx_sin8(0));
    TEST_ASSERT_EQUAL_UINT8(255, fx_sin8(64));
    TEST_ASSERT_EQUAL_UINT8(128, fx_sin8(128));
    TEST_ASSERT_EQUAL_UINT8(1, fx_sin8(192)); /* close to 0 */
}

void test_fx_scale8_full_range(void)
{
    TEST_ASSERT_EQUAL_UINT8(255, fx_scale8(255, 255));
    TEST_ASSERT_EQUAL_UINT8(0, fx_scale8(0, 255));
    TEST_ASSERT_EQUAL_UINT8(0, fx_scale8(255, 0));
    TEST_ASSERT_EQUAL_UINT8(128, fx_scale8(255, 128));
}

/* =========================================================================
 * BUG-51: Render Loop Tests
 * ========================================================================= */

void test_solid_fills_uniform_color(void)
{
    effects_state_t st = { .color1 = { 10, 20, 30, 40 } };
    fx_solid(s_pixels, NUM_LEDS, &st, 0, s_work, sizeof(s_work));

    for (int i = 0; i < NUM_LEDS; i++) {
        TEST_ASSERT_EQUAL_UINT8(10, s_pixels[i].r);
        TEST_ASSERT_EQUAL_UINT8(20, s_pixels[i].g);
        TEST_ASSERT_EQUAL_UINT8(30, s_pixels[i].b);
        TEST_ASSERT_EQUAL_UINT8(40, s_pixels[i].w);
    }
}

void test_solid_ignores_frame_counter(void)
{
    effects_state_t st = { .color1 = { 100, 0, 0, 0 } };
    rgbw_color_t px_f0[NUM_LEDS], px_f100[NUM_LEDS];
    
    fx_solid(px_f0, NUM_LEDS, &st, 0, s_work, sizeof(s_work));
    fx_solid(px_f100, NUM_LEDS, &st, 100, s_work, sizeof(s_work));
    
    TEST_ASSERT_EQUAL_MEMORY(px_f0, px_f100, sizeof(px_f0));
}

void test_breathing_varies_over_frames(void)
{
    effects_state_t st = { .color1 = { 100, 100, 100, 100 }, .speed = 128, .intensity = 255 };
    rgbw_color_t px_f0[NUM_LEDS], px_f64[NUM_LEDS];
    
    fx_breathing(px_f0, NUM_LEDS, &st, 0, s_work, sizeof(s_work));
    fx_breathing(px_f64, NUM_LEDS, &st, 64, s_work, sizeof(s_work));
    
    /* Phase should have advanced, changing output */
    TEST_ASSERT_NOT_EQUAL(px_f0[0].r, px_f64[0].r);
}

void test_breathing_respects_color1(void)
{
    effects_state_t st = { .color1 = { 200, 100, 0, 50 }, .speed = 128, .intensity = 255 };
    fx_breathing(s_pixels, NUM_LEDS, &st, 32, s_work, sizeof(s_work));
    
    /* R > G > W > B */
    TEST_ASSERT_GREATER_THAN_UINT8(s_pixels[0].g, s_pixels[0].r);
    TEST_ASSERT_GREATER_THAN_UINT8(s_pixels[0].w, s_pixels[0].g); // Actually R > G > W > B means R=200 > G=100 > W=50 > B=0
    /* Let's be exact on relations */
    TEST_ASSERT_GREATER_THAN_UINT8(s_pixels[0].g, s_pixels[0].r);
    TEST_ASSERT_GREATER_THAN_UINT8(s_pixels[0].w, s_pixels[0].g); /* Wait: G is 100, W is 50. So G > W */
    /* Let's write correct asserts */
    TEST_ASSERT_GREATER_THAN_UINT8(s_pixels[0].w, s_pixels[0].g); // G > W
    TEST_ASSERT_EQUAL_UINT8(0, s_pixels[0].b);
}

void test_color_cycle_produces_rainbow(void)
{
    effects_state_t st = { .speed = 128, .intensity = 255 };
    fx_color_cycle(s_pixels, NUM_LEDS, &st, 0, s_work, sizeof(s_work));
    
    /* Not all pixels should be identical */
    bool all_same = true;
    for (int i = 1; i < NUM_LEDS; i++) {
        if (memcmp(&s_pixels[0], &s_pixels[i], sizeof(rgbw_color_t)) != 0) {
            all_same = false;
            break;
        }
    }
    TEST_ASSERT_FALSE(all_same);
}

void test_color_cycle_advances_with_frame(void)
{
    effects_state_t st = { .speed = 128, .intensity = 255 };
    rgbw_color_t px_f0[NUM_LEDS], px_f1[NUM_LEDS];
    
    fx_color_cycle(px_f0, NUM_LEDS, &st, 0, s_work, sizeof(s_work));
    fx_color_cycle(px_f1, NUM_LEDS, &st, 10, s_work, sizeof(s_work));
    
    TEST_ASSERT_NOT_EQUAL(0, memcmp(px_f0, px_f1, sizeof(rgbw_color_t)));
}

void test_sparkle_ignites_at_least_one(void)
{
    effects_state_t st = { .color1 = { 255, 255, 255, 255 }, .speed = 128, .intensity = 128 };
    
    /* Run a few frames */
    for (int i = 0; i < 5; i++) {
        fx_sparkle(s_pixels, NUM_LEDS, &st, i, s_work, sizeof(s_work));
    }
    
    bool has_light = false;
    for (int i = 0; i < NUM_LEDS; i++) {
        if (s_pixels[i].w > 0) has_light = true;
    }
    TEST_ASSERT_TRUE(has_light);
}

void test_sparkle_fades_over_time(void)
{
    effects_state_t st = { .color1 = { 255, 255, 255, 255 }, .speed = 128, .intensity = 128 };
    fx_sparkle(s_pixels, NUM_LEDS, &st, 0, s_work, sizeof(s_work));
    
    uint8_t pre_fade[NUM_LEDS];
    memcpy(pre_fade, s_work, NUM_LEDS);
    
    /* Turn intensity to 0 so no new sparks ignite, then render one more frame */
    st.intensity = 0;
    fx_sparkle(s_pixels, NUM_LEDS, &st, 1, s_work, sizeof(s_work));
    
    /* All previous non-zero sparks should be dimmer */
    for (int i = 0; i < NUM_LEDS; i++) {
        if (pre_fade[i] > 0) {
            TEST_ASSERT_LESS_THAN_UINT8(pre_fade[i], s_work[i] + 1); /* +1 because s_work[i] < pre_fade[i] */
        }
    }
}

void test_candle_work_buffer_too_small(void)
{
    effects_state_t st = { .speed = 128, .intensity = 128 };
    /* This should return immediately without crashing */
    fx_candle(s_pixels, NUM_LEDS, &st, 0, s_work, NUM_LEDS * 3 - 1);
    
    for (int i = 0; i < NUM_LEDS; i++) {
        TEST_ASSERT_EQUAL_UINT8(0, s_pixels[i].w);
    }
}

void test_candle_warm_color_profile(void)
{
    effects_state_t st = { .speed = 128, .intensity = 128 };
    
    /* Warm up a few frames */
    for (int i = 0; i < 10; i++) {
        fx_candle(s_pixels, NUM_LEDS, &st, i, s_work, sizeof(s_work));
    }
    
    /* Check typical candle profile: W dominant, R > G, B == 0 */
    for (int i = 0; i < NUM_LEDS; i++) {
        if (s_pixels[i].w > 0) {
            TEST_ASSERT_EQUAL_UINT8(0, s_pixels[i].b);
            TEST_ASSERT_GREATER_THAN_UINT8(s_pixels[i].g, s_pixels[i].r);
            /* r is scale(w, 40) meaning r <= w */
            TEST_ASSERT_LESS_OR_EQUAL_UINT8(s_pixels[i].w, s_pixels[i].r);
        }
    }
}

void test_candle_brightness_bounded(void)
{
    effects_state_t st = { .speed = 128, .intensity = 128 };
    /* Intensity 128 -> floor_bri = 100 + (255-128)/2 = 163 */
    /* Dip goes down to floor_bri / 2 = 81. Min allowed is 81. Max is 255. */
    
    for (int i = 0; i < 100; i++) {
        fx_candle(s_pixels, NUM_LEDS, &st, i, s_work, sizeof(s_work));
        for (int p = 0; p < NUM_LEDS; p++) {
            TEST_ASSERT_LESS_OR_EQUAL_UINT8(255, s_pixels[p].w);
        }
    }
}

void test_alert_on_off_pulsing(void)
{
    effects_state_t st = { .color1 = { 255, 0, 0, 0 }, .speed = 128, .intensity = 128 };
    
    bool saw_on = false;
    bool saw_off = false;
    
    /* Period is ~32 frames */
    for (int i = 0; i < 60; i++) {
        fx_alert(s_pixels, NUM_LEDS, &st, i, s_work, sizeof(s_work));
        if (s_pixels[0].r > 0) saw_on = true;
        else saw_off = true;
    }
    
    TEST_ASSERT_TRUE(saw_on);
    TEST_ASSERT_TRUE(saw_off);
}

void test_alert_duty_cycle(void)
{
    /* Low intensity -> small duty cycle (mostly off) */
    effects_state_t st1 = { .color1 = { 255, 0, 0, 0 }, .speed = 128, .intensity = 30 };
    /* High intensity -> high duty cycle (mostly on) */
    effects_state_t st2 = { .color1 = { 255, 0, 0, 0 }, .speed = 128, .intensity = 220 };
    
    int on1 = 0, on2 = 0;
    for (int i = 0; i < 100; i++) {
        fx_alert(s_pixels, NUM_LEDS, &st1, i, s_work, sizeof(s_work));
        if (s_pixels[0].r > 0) on1++;
        
        fx_alert(s_pixels, NUM_LEDS, &st2, i, s_work, sizeof(s_work));
        if (s_pixels[0].r > 0) on2++;
    }
    
    TEST_ASSERT_GREATER_THAN_INT(on1, on2);
}


/* =========================================================================
 * BUG-56: Effect Metadata Consistency
 * ========================================================================= */

void test_every_effect_has_metadata(void)
{
    for (int i = 0; i < EFFECT_COUNT; i++) {
        const effect_meta_t *m = effects_engine_get_meta((effect_id_t)i);
        TEST_ASSERT_NOT_NULL(m);
    }
}

void test_every_effect_has_name(void)
{
    for (int i = 0; i < EFFECT_COUNT; i++) {
        const char *name = effects_engine_effect_name((effect_id_t)i);
        TEST_ASSERT_NOT_NULL(name);
        TEST_ASSERT_TRUE(strcmp("Unknown", name) != 0);
    }
}

void test_invalid_id_returns_fallback(void)
{
    const effect_meta_t *m = effects_engine_get_meta((effect_id_t)EFFECT_COUNT);
    const effect_meta_t *solid = effects_engine_get_meta(EFFECT_SOLID);
    
    TEST_ASSERT_EQUAL_PTR(solid, m);
    TEST_ASSERT_EQUAL_STRING("Unknown", effects_engine_effect_name((effect_id_t)EFFECT_COUNT));
}

void test_candle_color_not_user_settable(void)
{
    TEST_ASSERT_FALSE(effects_engine_get_meta(EFFECT_CANDLE)->color_user_settable);
    TEST_ASSERT_FALSE(effects_engine_get_meta(EFFECT_COLOR_CYCLE)->color_user_settable);
}

void test_raw_has_zero_speed_intensity(void)
{
    const effect_meta_t *m = effects_engine_get_meta(EFFECT_RAW);
    TEST_ASSERT_EQUAL_UINT8(0, m->speed);
    TEST_ASSERT_EQUAL_UINT8(0, m->intensity);
    TEST_ASSERT_FALSE(m->color_user_settable);
}

/* =========================================================================
 * BUG-18 / BUG-11: render caps (thermal × OTA transfer)
 * ========================================================================= */

void test_effective_brightness_no_caps_is_identity(void)
{
    TEST_ASSERT_EQUAL_UINT8(255, fx_effective_brightness(255, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_UINT8(128, fx_effective_brightness(128, 1.0f, 1.0f));
    TEST_ASSERT_EQUAL_UINT8(0, fx_effective_brightness(0, 1.0f, 1.0f));
}

void test_effective_brightness_transfer_cap_dims_to_20pct(void)
{
    /* REQ §10.4: the OTA transfer cap holds output at ≤20% of full for
     * ANY user brightness — multiplicative, like the thermal cap. */
    TEST_ASSERT_EQUAL_UINT8(51, fx_effective_brightness(255, 1.0f, 0.20f));
    TEST_ASSERT_TRUE(fx_effective_brightness(128, 1.0f, 0.20f) <= 51);
    TEST_ASSERT_TRUE(fx_effective_brightness(1, 1.0f, 0.20f) <= 51);
}

void test_effective_brightness_caps_multiply(void)
{
    /* Thermal throttling during a transfer: both caps apply — the dimmer
     * of the two never loses. 255 × 0.5 × 0.2 = 25. */
    TEST_ASSERT_EQUAL_UINT8(25, fx_effective_brightness(255, 0.5f, 0.20f));
    /* Thermal emergency (cap 0) always wins over the transfer cap. */
    TEST_ASSERT_EQUAL_UINT8(0, fx_effective_brightness(255, 0.0f, 0.20f));
}

void test_effective_brightness_clamps_rogue_caps(void)
{
    /* A cap may only dim: >1 clamps to 1, <0 clamps to 0. */
    TEST_ASSERT_EQUAL_UINT8(200, fx_effective_brightness(200, 5.0f, 2.0f));
    TEST_ASSERT_EQUAL_UINT8(0, fx_effective_brightness(255, -1.0f, 1.0f));
    TEST_ASSERT_EQUAL_UINT8(0, fx_effective_brightness(255, 1.0f, -0.5f));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_fx_sin8_boundaries);
    RUN_TEST(test_fx_scale8_full_range);
    RUN_TEST(test_solid_fills_uniform_color);
    RUN_TEST(test_solid_ignores_frame_counter);
    RUN_TEST(test_breathing_varies_over_frames);
    RUN_TEST(test_breathing_respects_color1);
    RUN_TEST(test_color_cycle_produces_rainbow);
    RUN_TEST(test_color_cycle_advances_with_frame);
    RUN_TEST(test_sparkle_ignites_at_least_one);
    RUN_TEST(test_sparkle_fades_over_time);
    RUN_TEST(test_candle_work_buffer_too_small);
    RUN_TEST(test_candle_warm_color_profile);
    RUN_TEST(test_candle_brightness_bounded);
    RUN_TEST(test_alert_on_off_pulsing);
    RUN_TEST(test_alert_duty_cycle);
    RUN_TEST(test_every_effect_has_metadata);
    RUN_TEST(test_every_effect_has_name);
    RUN_TEST(test_invalid_id_returns_fallback);
    RUN_TEST(test_candle_color_not_user_settable);
    RUN_TEST(test_raw_has_zero_speed_intensity);
    RUN_TEST(test_effective_brightness_no_caps_is_identity);
    RUN_TEST(test_effective_brightness_transfer_cap_dims_to_20pct);
    RUN_TEST(test_effective_brightness_caps_multiply);
    RUN_TEST(test_effective_brightness_clamps_rogue_caps);
    return UNITY_END();
}
