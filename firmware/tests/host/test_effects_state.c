// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Effects Engine State Unit Tests
 *
 * Tests the effects_state_t struct layout, default values,
 * effect metadata table, fx_scale8 brightness helper, and
 * effect name lookups against the real effects_engine.c.
 *
 * REQ §9.1: Factory default must be full brightness warm white.
 */

#include "unity.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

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
 * effects_state_t struct size stability
 *
 * The effects state is saved as a raw NVS blob. If the struct size
 * changes, older NVS data will be misinterpreted. This test catches
 * accidental struct layout changes.
 * ========================================================================= */

void test_effects_state_struct_size_is_stable(void)
{
    /* Current expected size: bool(1) + enum(4) + u8(1) + u8(1) +
     * rgbw(4) + rgbw(4) + u8(1) + u16(2) + enum(4) = ~22 bytes
     * But with alignment padding it's typically 24 bytes on 32-bit.
     * We test the actual compiled size to catch any change. */
    size_t current_size = sizeof(effects_state_t);

    /* If this test fails, you've changed the struct layout.
     * Update this expected value AND ensure NVS migration handles it. */
    TEST_ASSERT_MESSAGE(
        current_size > 0,
        "effects_state_t must have non-zero size"
    );

    /* Record the size for documentation — update if struct changes */
    char msg[128];
    snprintf(msg, sizeof(msg),
             "effects_state_t is %zu bytes (update test if intentional change)",
             current_size);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(28, current_size, msg);
}

/**
 * Custom Wi-Fi and Zigbee save this struct whole and read it back by position,
 * and effects_engine_init() discards the saved state if the size differs, so a
 * reordered field or a renumbered effect silently changes what a lamp restores
 * after an update. If this fails, add an NVS migration (AGENTS.md §6).
 */
void test_effects_state_layout_and_effect_ids_are_stable(void)
{
    TEST_ASSERT_EQUAL_size_t(0,  offsetof(effects_state_t, on));
    TEST_ASSERT_EQUAL_size_t(4,  offsetof(effects_state_t, effect));
    TEST_ASSERT_EQUAL_size_t(8,  offsetof(effects_state_t, speed));
    TEST_ASSERT_EQUAL_size_t(9,  offsetof(effects_state_t, intensity));
    TEST_ASSERT_EQUAL_size_t(10, offsetof(effects_state_t, color1));
    TEST_ASSERT_EQUAL_size_t(14, offsetof(effects_state_t, color2));
    TEST_ASSERT_EQUAL_size_t(18, offsetof(effects_state_t, brightness));
    TEST_ASSERT_EQUAL_size_t(20, offsetof(effects_state_t, mireds));
    TEST_ASSERT_EQUAL_size_t(24, offsetof(effects_state_t, ww_boost));

    TEST_ASSERT_EQUAL_INT(0, EFFECT_SOLID);
    TEST_ASSERT_EQUAL_INT(1, EFFECT_BREATHING);
    TEST_ASSERT_EQUAL_INT(2, EFFECT_COLOR_CYCLE);
    TEST_ASSERT_EQUAL_INT(3, EFFECT_SPARKLE);
    TEST_ASSERT_EQUAL_INT(4, EFFECT_CANDLE);
    TEST_ASSERT_EQUAL_INT(5, EFFECT_ALERT);
    TEST_ASSERT_EQUAL_INT(6, EFFECT_RAW);

    TEST_ASSERT_EQUAL_size_t(0, offsetof(rgbw_color_t, r));
    TEST_ASSERT_EQUAL_size_t(1, offsetof(rgbw_color_t, g));
    TEST_ASSERT_EQUAL_size_t(2, offsetof(rgbw_color_t, b));
    TEST_ASSERT_EQUAL_size_t(3, offsetof(rgbw_color_t, w));

    TEST_ASSERT_EQUAL_INT(0, WW_BOOST_OFF);
    TEST_ASSERT_EQUAL_INT(1, WW_BOOST_LOW);
    TEST_ASSERT_EQUAL_INT(2, WW_BOOST_MEDIUM);
    TEST_ASSERT_EQUAL_INT(3, WW_BOOST_HIGH);
}

/* =========================================================================
 * Factory default state matches REQ §9.1 (via real effects_engine_init)
 * ========================================================================= */

void test_factory_default_is_warm_white_full_brightness(void)
{
    /* Initialise the real effects engine with an empty NVS (the default host
     * NVS shim returns ESP_ERR_NVS_NOT_FOUND) and inspect the resulting state
     * via effects_engine_get_state(). */
    effects_engine_config_t cfg = {
        .led_strip  = (led_strip_handle_t)0xA1u,
        .num_leds   = 11,
        .boot_power = LAMP_BOOT_POWER_RESTORE,
    };
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_init(&cfg));

    effects_state_t defaults;
    memset(&defaults, 0xFF, sizeof(defaults));
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_get_state(&defaults));

    /* REQ §9.1: full brightness warm white */
    TEST_ASSERT_FALSE_MESSAGE(defaults.on,
        "Default restored state with empty NVS is off before boot_power override");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(255, defaults.brightness,
        "REQ §9.1: Factory default brightness must be 255");
    TEST_ASSERT_EQUAL_INT_MESSAGE(WW_BOOST_OFF, defaults.ww_boost,
        "REQ §9.1: Factory default has no RGB mixed into the warm white");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, defaults.color1.r,
        "REQ §9.1: Warm white has R=0 (dedicated WW die only)");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, defaults.color1.g,
        "REQ §9.1: Warm white has G=0");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, defaults.color1.b,
        "REQ §9.1: Warm white has B=0");
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(255, defaults.color1.w,
        "REQ §9.1: Warm white has W=255 (full WW die)");
    TEST_ASSERT_EQUAL_INT_MESSAGE(EFFECT_SOLID, defaults.effect,
        "REQ §9.1: Default effect must be Solid");
    TEST_ASSERT_EQUAL_UINT8(128, defaults.speed);
    TEST_ASSERT_EQUAL_UINT8(128, defaults.intensity);
    TEST_ASSERT_EQUAL_INT(WW_BOOST_OFF, defaults.ww_boost);
}

/* =========================================================================
 * fx_scale8 — brightness scaling helper boundary cases
 * ========================================================================= */

void test_scale8_zero_scale_gives_zero(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, fx_scale8(255, 0));
    TEST_ASSERT_EQUAL_UINT8(0, fx_scale8(128, 0));
    TEST_ASSERT_EQUAL_UINT8(0, fx_scale8(1, 0));
}

void test_scale8_full_scale_gives_input(void)
{
    TEST_ASSERT_EQUAL_UINT8(255, fx_scale8(255, 255));
    TEST_ASSERT_EQUAL_UINT8(128, fx_scale8(128, 255));
    TEST_ASSERT_EQUAL_UINT8(1, fx_scale8(1, 255));
}

void test_scale8_zero_value_gives_zero(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, fx_scale8(0, 255));
    TEST_ASSERT_EQUAL_UINT8(0, fx_scale8(0, 128));
    TEST_ASSERT_EQUAL_UINT8(0, fx_scale8(0, 0));
}

void test_scale8_half_brightness(void)
{
    /* 255 * (128+1) >> 8 = 255 * 129 / 256 = 128 */
    TEST_ASSERT_EQUAL_UINT8(128, fx_scale8(255, 128));
    /* 128 * (128+1) >> 8 = 128 * 129 / 256 = 64 */
    TEST_ASSERT_EQUAL_UINT8(64, fx_scale8(128, 128));
}

void test_scale8_commutative(void)
{
    /* scale8(a, b) == scale8(b, a) */
    TEST_ASSERT_EQUAL_UINT8(fx_scale8(200, 100), fx_scale8(100, 200));
}

/* =========================================================================
 * Effect metadata table
 * ========================================================================= */

void test_solid_effect_is_color_settable(void)
{
    const effect_meta_t *meta = effects_engine_get_meta(EFFECT_SOLID);
    TEST_ASSERT_NOT_NULL(meta);
    TEST_ASSERT_TRUE(meta->color_user_settable);
}

void test_color_cycle_effect_is_not_color_settable(void)
{
    const effect_meta_t *meta = effects_engine_get_meta(EFFECT_COLOR_CYCLE);
    TEST_ASSERT_NOT_NULL(meta);
    TEST_ASSERT_FALSE(meta->color_user_settable);
}

void test_candle_effect_is_not_color_settable(void)
{
    const effect_meta_t *meta = effects_engine_get_meta(EFFECT_CANDLE);
    TEST_ASSERT_NOT_NULL(meta);
    TEST_ASSERT_FALSE(meta->color_user_settable);
}

void test_invalid_effect_id_returns_solid_meta(void)
{
    const effect_meta_t *meta = effects_engine_get_meta(EFFECT_COUNT + 5);
    const effect_meta_t *solid = effects_engine_get_meta(EFFECT_SOLID);
    TEST_ASSERT_NOT_NULL(meta);
    TEST_ASSERT_EQUAL_PTR(solid, meta);
}

/* =========================================================================
 * Effect name lookup
 * ========================================================================= */

void test_effect_name_solid(void)
{
    const char *name = effects_engine_effect_name(EFFECT_SOLID);
    TEST_ASSERT_EQUAL_STRING("Solid", name);
}

void test_effect_name_breathing(void)
{
    const char *name = effects_engine_effect_name(EFFECT_BREATHING);
    TEST_ASSERT_EQUAL_STRING("Breathing", name);
}

void test_effect_names_are_the_published_names(void)
{
    /* The names /api/effects and the UIs show. Written out here as the
     * expected contract, not copied from the engine: since SH-21 the engine's
     * own table is the one under test. */
    static const char *const expected[EFFECT_COUNT] = {
        [EFFECT_SOLID]       = "Solid",
        [EFFECT_BREATHING]   = "Breathing",
        [EFFECT_COLOR_CYCLE] = "Color Cycle",
        [EFFECT_SPARKLE]     = "Sparkle",
        [EFFECT_CANDLE]      = "Candle",
        [EFFECT_ALERT]       = "Alert",
        [EFFECT_RAW]         = "Raw",
    };
    for (int i = 0; i < EFFECT_COUNT; i++) {
        TEST_ASSERT_NOT_NULL(expected[i]);
        TEST_ASSERT_EQUAL_STRING(expected[i], effects_engine_effect_name((effect_id_t)i));
    }
}

void test_effect_name_invalid_returns_unknown(void)
{
    const char *name = effects_engine_effect_name(EFFECT_COUNT + 10);
    TEST_ASSERT_EQUAL_STRING("Unknown", name);
}

/* =========================================================================
 * Effect ID enum is contiguous and EFFECT_COUNT is correct
 * ========================================================================= */

void test_effect_count_is_correct(void)
{
    TEST_ASSERT_EQUAL_INT(7, EFFECT_COUNT);
}

void test_effect_visible_count_excludes_raw(void)
{
    TEST_ASSERT_EQUAL_INT(EFFECT_RAW, EFFECT_VISIBLE_COUNT);
    TEST_ASSERT_LESS_THAN_INT(EFFECT_COUNT, EFFECT_VISIBLE_COUNT);
}

/* =========================================================================
 * Predefined color constants
 * ========================================================================= */

void test_color_black_is_all_zeros(void)
{
    rgbw_color_t black = COLOR_BLACK;
    TEST_ASSERT_EQUAL_UINT8(0, black.r);
    TEST_ASSERT_EQUAL_UINT8(0, black.g);
    TEST_ASSERT_EQUAL_UINT8(0, black.b);
    TEST_ASSERT_EQUAL_UINT8(0, black.w);
}

void test_color_white_ww_is_w_only(void)
{
    rgbw_color_t ww = COLOR_WHITE_WW;
    TEST_ASSERT_EQUAL_UINT8(0, ww.r);
    TEST_ASSERT_EQUAL_UINT8(0, ww.g);
    TEST_ASSERT_EQUAL_UINT8(0, ww.b);
    TEST_ASSERT_EQUAL_UINT8(255, ww.w);
}

/* =========================================================================
 * Main
 * ========================================================================= */

int main(void)
{
    UNITY_BEGIN();

    /* Struct stability */
    RUN_TEST(test_effects_state_struct_size_is_stable);
    RUN_TEST(test_effects_state_layout_and_effect_ids_are_stable);

    /* Factory defaults (REQ §9.1) */
    RUN_TEST(test_factory_default_is_warm_white_full_brightness);

    /* fx_scale8 */
    RUN_TEST(test_scale8_zero_scale_gives_zero);
    RUN_TEST(test_scale8_full_scale_gives_input);
    RUN_TEST(test_scale8_zero_value_gives_zero);
    RUN_TEST(test_scale8_half_brightness);
    RUN_TEST(test_scale8_commutative);

    /* Effect metadata */
    RUN_TEST(test_solid_effect_is_color_settable);
    RUN_TEST(test_color_cycle_effect_is_not_color_settable);
    RUN_TEST(test_candle_effect_is_not_color_settable);
    RUN_TEST(test_invalid_effect_id_returns_solid_meta);

    /* Effect names */
    RUN_TEST(test_effect_name_solid);
    RUN_TEST(test_effect_name_breathing);
    RUN_TEST(test_effect_names_are_the_published_names);
    RUN_TEST(test_effect_name_invalid_returns_unknown);

    /* Enum integrity */
    RUN_TEST(test_effect_count_is_correct);
    RUN_TEST(test_effect_visible_count_excludes_raw);

    /* Color constants */
    RUN_TEST(test_color_black_is_all_zeros);
    RUN_TEST(test_color_white_ww_is_w_only);

    return UNITY_END();
}
