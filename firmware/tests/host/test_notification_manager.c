// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Notification Manager Tests (CW-13, CW-20)
 *
 * REQ §5.7 / alurix-local-wifi-api.md §3.6: 4-slot priority notification
 * overlay with auto-timeout (0–30 s), same-priority replacement,
 * lowest-number priority selection, clear/clear_all, and
 * solid/pulse/flash/wipe rendering (CW-20).
 *
 * CW-13 — the brightness custom-wifi's notification overlay renders at.
 * A notification's `brightness` of 0 means "use the lamp's brightness":
 * the overlay is scaled by the lamp's level while the lamp is on, and
 * renders at full while it is off (an off lamp has no current brightness,
 * and a doorbell notification must still be seen). An explicit 1–255 is
 * used as given. The engine renders an active notification at frame
 * brightness 255 (effects_engine.c), so this scale is the only one applied.
 *
 * Before CW-13 the 0 case always rendered at 255, so a notification on a
 * lamp dimmed to a nightlight came up at full.
 *
 * notification_manager.c is compiled in via #include, the way
 * test_effects_publish.c includes effects_engine.c: the mock
 * freertos/task.h is deliberately empty, so the tick source it needs is
 * defined here, where the test controls it.
 */

#include "unity.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define portTICK_PERIOD_MS 1

static uint32_t s_mock_ticks = 0;
static uint32_t xTaskGetTickCount(void) { return s_mock_ticks; }

#include "notification_manager.c"

/* ---- effects_engine_get_state(): the lamp state the overlay reads ---- */

static effects_state_t s_lamp;
static esp_err_t       s_lamp_ret = ESP_OK;

esp_err_t effects_engine_get_state(effects_state_t *out_state)
{
    if (s_lamp_ret == ESP_OK) *out_state = s_lamp;
    return s_lamp_ret;
}

#define N_LEDS 11

static const rgbw_color_t RED = { .r = 200, .g = 0, .b = 0, .w = 40 };
static rgbw_color_t s_px[N_LEDS];

void setUp(void)
{
    static bool initialised = false;
    if (!initialised) {
        TEST_ASSERT_EQUAL(ESP_OK, notification_manager_init());
        initialised = true;
    }
    notification_manager_clear_all();
    s_mock_ticks = 1000;
    s_lamp = (effects_state_t){ .on = true, .brightness = 100 };
    s_lamp_ret = ESP_OK;
    memset(s_px, 0, sizeof(s_px));
}

void tearDown(void) {}

static void assert_all_pixels_scaled_by(uint8_t bri)
{
    for (int i = 0; i < N_LEDS; i++) {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(fx_scale8(RED.r, bri), s_px[i].r,
            "red channel not scaled by the expected brightness");
        TEST_ASSERT_EQUAL_UINT8(fx_scale8(RED.w, bri), s_px[i].w);
        TEST_ASSERT_EQUAL_UINT8(0, s_px[i].g);
    }
}

void test_brightness_zero_follows_the_lamp_while_it_is_on(void)
{
    /* CW-13: brightness 0 on a lamp at 100 renders at 100, not 255. */
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_SOLID, 0, 0));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    assert_all_pixels_scaled_by(100);
}

void test_brightness_zero_renders_full_while_the_lamp_is_off(void)
{
    s_lamp.on = false;   /* the stored brightness (100) must not be used */
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_SOLID, 0, 0));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    assert_all_pixels_scaled_by(255);
}

void test_brightness_zero_renders_full_when_the_lamp_state_is_unreadable(void)
{
    s_lamp_ret = ESP_ERR_INVALID_ARG;   /* engine not initialised */
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_SOLID, 0, 0));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    assert_all_pixels_scaled_by(255);
}

void test_explicit_brightness_ignores_the_lamp(void)
{
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_SOLID, 50, 0));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    assert_all_pixels_scaled_by(50);

    s_lamp.on = false;
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    assert_all_pixels_scaled_by(50);
}

void test_render_reports_nothing_once_the_notification_expires(void)
{
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_SOLID, 0, 500));
    s_mock_ticks += 499;
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    s_mock_ticks += 1;
    TEST_ASSERT_FALSE(notification_manager_render(s_px, N_LEDS, 0));
}

/* =========================================================================
 * Initialisation & Effect Name Mapping
 * ========================================================================= */

void test_double_init_returns_invalid_state(void)
{
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, notification_manager_init());
}

void test_calls_before_init_fail_gracefully(void)
{
    s_initialised = false;
    rgbw_color_t c = { 255, 0, 0, 0 };
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE,
                      notification_manager_set(10, c, NOTIFY_FX_SOLID, 255, 1000));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, notification_manager_clear(10));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, notification_manager_clear_all());
    TEST_ASSERT_FALSE(notification_manager_is_active());
    TEST_ASSERT_EQUAL_INT(0, notification_manager_active_count());
    TEST_ASSERT_FALSE(notification_manager_render(s_px, N_LEDS, 0));
    s_initialised = true;
}

void test_effect_name_round_trip(void)
{
    TEST_ASSERT_EQUAL_INT(NOTIFY_FX_SOLID, notification_effect_from_name("solid"));
    TEST_ASSERT_EQUAL_INT(NOTIFY_FX_PULSE, notification_effect_from_name("pulse"));
    TEST_ASSERT_EQUAL_INT(NOTIFY_FX_FLASH, notification_effect_from_name("flash"));
    TEST_ASSERT_EQUAL_INT(NOTIFY_FX_WIPE,  notification_effect_from_name("wipe"));
    TEST_ASSERT_EQUAL_INT(-1, notification_effect_from_name("rainbow"));
    TEST_ASSERT_EQUAL_INT(-1, notification_effect_from_name(NULL));

    TEST_ASSERT_EQUAL_STRING("solid",   notification_effect_name(NOTIFY_FX_SOLID));
    TEST_ASSERT_EQUAL_STRING("pulse",   notification_effect_name(NOTIFY_FX_PULSE));
    TEST_ASSERT_EQUAL_STRING("flash",   notification_effect_name(NOTIFY_FX_FLASH));
    TEST_ASSERT_EQUAL_STRING("wipe",    notification_effect_name(NOTIFY_FX_WIPE));
    TEST_ASSERT_EQUAL_STRING("unknown", notification_effect_name(NOTIFY_FX_COUNT));
}

/* =========================================================================
 * Validation & Clamping
 * ========================================================================= */

void test_priority_and_effect_bounds_validation(void)
{
    rgbw_color_t c = { 100, 0, 0, 0 };
    /* Priority 0 and 255 are out of bounds (valid range is 1..254) */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      notification_manager_set(0, c, NOTIFY_FX_SOLID, 255, 1000));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      notification_manager_set(255, c, NOTIFY_FX_SOLID, 255, 1000));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      notification_manager_set(10, c, NOTIFY_FX_COUNT, 255, 1000));

    /* Boundary priorities 1 and 254 are valid */
    TEST_ASSERT_EQUAL(ESP_OK,
                      notification_manager_set(1, c, NOTIFY_FX_SOLID, 255, 1000));
    TEST_ASSERT_EQUAL(ESP_OK,
                      notification_manager_set(254, c, NOTIFY_FX_SOLID, 255, 1000));
    TEST_ASSERT_EQUAL_INT(2, notification_manager_active_count());
}

void test_duration_clamped_to_max_30s(void)
{
    rgbw_color_t c = { 0, 255, 0, 0 };
    TEST_ASSERT_EQUAL(ESP_OK,
                      notification_manager_set(50, c, NOTIFY_FX_SOLID, 200, 99999));

    notify_slot_t slots[NOTIFY_MAX_SLOTS];
    int n = notification_manager_get_slots(slots);
    TEST_ASSERT_EQUAL_INT(1, n);
    TEST_ASSERT_EQUAL_UINT32(NOTIFY_MAX_DURATION_MS, slots[0].duration_ms);
}

/* =========================================================================
 * Slot Priority, Replacement, Capacity & Expiry
 * ========================================================================= */

void test_lowest_priority_number_wins_display(void)
{
    rgbw_color_t red   = { 255, 0, 0, 0 };
    rgbw_color_t green = { 0, 255, 0, 0 };
    rgbw_color_t blue  = { 0, 0, 255, 0 };

    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(100, green, NOTIFY_FX_SOLID, 255, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(10,  red,   NOTIFY_FX_SOLID, 255, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(200, blue,  NOTIFY_FX_SOLID, 255, 5000));

    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    TEST_ASSERT_EQUAL_UINT8(255, s_px[0].r);
    TEST_ASSERT_EQUAL_UINT8(0,   s_px[0].g);
    TEST_ASSERT_EQUAL_UINT8(0,   s_px[0].b);
}

void test_same_priority_replaces_existing_slot_in_place(void)
{
    rgbw_color_t red   = { 255, 0, 0, 0 };
    rgbw_color_t green = { 0, 255, 0, 0 };

    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(42, red,   NOTIFY_FX_SOLID, 255, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(42, green, NOTIFY_FX_SOLID, 128, 8000));
    TEST_ASSERT_EQUAL_INT(1, notification_manager_active_count());

    notify_slot_t slots[NOTIFY_MAX_SLOTS];
    TEST_ASSERT_EQUAL_INT(1, notification_manager_get_slots(slots));
    TEST_ASSERT_EQUAL_UINT8(255, slots[0].color.g);
    TEST_ASSERT_EQUAL_UINT8(128, slots[0].brightness);
    TEST_ASSERT_EQUAL_UINT32(8000, slots[0].duration_ms);
}

void test_four_slots_capacity_and_expiry_reclaim(void)
{
    rgbw_color_t c = { 50, 50, 50, 0 };
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(10, c, NOTIFY_FX_SOLID, 255, 2000));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(20, c, NOTIFY_FX_SOLID, 255, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(30, c, NOTIFY_FX_SOLID, 255, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(40, c, NOTIFY_FX_SOLID, 255, 5000));

    /* 5th distinct priority while all 4 are active must return ESP_ERR_NO_MEM */
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM,
                      notification_manager_set(50, c, NOTIFY_FX_SOLID, 255, 5000));

    /* Advance past slot 10's 2000 ms timeout; setting priority 50 now reclaims that slot */
    s_mock_ticks += 2000;
    TEST_ASSERT_EQUAL(ESP_OK,
                      notification_manager_set(50, c, NOTIFY_FX_SOLID, 255, 5000));
    TEST_ASSERT_EQUAL_INT(4, notification_manager_active_count());
}

void test_expiry_falls_back_to_next_priority_and_persistent_survives(void)
{
    rgbw_color_t urgent = { 255, 0, 0, 0 };
    rgbw_color_t bg     = { 0, 0, 255, 0 };

    /* Priority 5 expires in 1000 ms; priority 100 is persistent (duration_ms = 0) */
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(5,   urgent, NOTIFY_FX_SOLID, 255, 1000));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(100, bg,     NOTIFY_FX_SOLID, 255, 0));

    s_mock_ticks += 999;
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    TEST_ASSERT_EQUAL_UINT8(255, s_px[0].r);

    /* At 1000 ms, priority 5 expires and persistent priority 100 takes over */
    s_mock_ticks += 1;
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    TEST_ASSERT_EQUAL_UINT8(0,   s_px[0].r);
    TEST_ASSERT_EQUAL_UINT8(255, s_px[0].b);

    /* Persistent slot stays active even after 1 hour */
    s_mock_ticks += 3600000;
    TEST_ASSERT_TRUE(notification_manager_is_active());
    TEST_ASSERT_EQUAL_INT(1, notification_manager_active_count());
}

void test_stop_notification_single_and_clear_all(void)
{
    rgbw_color_t c = { 10, 20, 30, 40 };
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(10, c, NOTIFY_FX_SOLID, 255, 5000));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(20, c, NOTIFY_FX_SOLID, 255, 5000));

    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, notification_manager_clear(99));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_clear(10));
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_FOUND, notification_manager_clear(10));
    TEST_ASSERT_EQUAL_INT(1, notification_manager_active_count());

    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_clear_all());
    TEST_ASSERT_FALSE(notification_manager_is_active());
    TEST_ASSERT_EQUAL_INT(0, notification_manager_active_count());
    TEST_ASSERT_FALSE(notification_manager_render(s_px, N_LEDS, 0));
}

/* =========================================================================
 * Rendering Math (solid, pulse, flash, wipe)
 * ========================================================================= */

void test_render_solid_brightness_scaling(void)
{
    rgbw_color_t c = { 200, 100, 50, 20 };
    /* brightness = 128 scales each channel via fx_scale8(ch, 128) */
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(10, c, NOTIFY_FX_SOLID, 128, 5000));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));

    for (int i = 0; i < N_LEDS; i++) {
        TEST_ASSERT_EQUAL_UINT8(fx_scale8(200, 128), s_px[i].r);
        TEST_ASSERT_EQUAL_UINT8(fx_scale8(100, 128), s_px[i].g);
        TEST_ASSERT_EQUAL_UINT8(fx_scale8(50,  128), s_px[i].b);
        TEST_ASSERT_EQUAL_UINT8(fx_scale8(20,  128), s_px[i].w);
    }
}

void test_render_wipe_progresses_across_ring_and_holds(void)
{
    rgbw_color_t c = { 0, 200, 0, 0 };
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(10, c, NOTIFY_FX_WIPE, 255, 5000));

    /* At t=0 (notify_frame=0 -> wipe_pos=0): only LED 0 is lit */
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    TEST_ASSERT_EQUAL_UINT8(200, s_px[0].g);
    TEST_ASSERT_EQUAL_UINT8(0,   s_px[1].g);
    TEST_ASSERT_EQUAL_UINT8(0,   s_px[N_LEDS - 1].g);

    /* At elapsed=200ms (notify_frame = 6 -> wipe_pos = 2): LEDs 0..2 lit, LED 3 dark */
    s_mock_ticks += 200;
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 6));
    TEST_ASSERT_EQUAL_UINT8(200, s_px[0].g);
    TEST_ASSERT_EQUAL_UINT8(200, s_px[2].g);
    TEST_ASSERT_EQUAL_UINT8(0,   s_px[3].g);

    /* At elapsed=1500ms (notify_frame = 45 >= 33): full ring lit and held */
    s_mock_ticks += 1300;
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 45));
    for (int i = 0; i < N_LEDS; i++) {
        TEST_ASSERT_EQUAL_UINT8(200, s_px[i].g);
    }
}

void test_render_flash_turns_off_within_each_period(void)
{
    /* CW-20: fx_alert reads intensity as its duty cycle. The overlay used to
     * pass 255 (100% duty), so a "flash" notification rendered solid on. */
    rgbw_color_t c = { 255, 0, 0, 0 };
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(10, c, NOTIFY_FX_FLASH, 255, 5000));

    /* The overlay times itself from the tick count (30 fps), not from the
     * engine's frame argument; 60 frames at 34 ms covers one alert period. */
    int on = 0, off = 0;
    for (uint32_t frame = 0; frame < 60; frame++) {
        TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, frame));
        if (s_px[0].r > 0) on++; else off++;
        s_mock_ticks += 34;
    }
    TEST_ASSERT_GREATER_THAN_INT_MESSAGE(0, off, "flash never turns off");
    TEST_ASSERT_GREATER_THAN_INT_MESSAGE(0, on, "flash never turns on");
}

void test_render_pulse_modulates_over_time(void)
{
    rgbw_color_t c = { 255, 0, 0, 0 };
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(10, c, NOTIFY_FX_PULSE, 255, 5000));
    uint8_t min_r = 255;
    uint8_t max_r = 0;
    for (int step = 0; step < 40; step++) {
        TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, (uint32_t)step));
        if (s_px[0].r < min_r) min_r = s_px[0].r;
        if (s_px[0].r > max_r) max_r = s_px[0].r;
        s_mock_ticks += 34;
    }
    TEST_ASSERT_GREATER_THAN_UINT8(min_r, max_r);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_brightness_zero_follows_the_lamp_while_it_is_on);
    RUN_TEST(test_brightness_zero_renders_full_while_the_lamp_is_off);
    RUN_TEST(test_brightness_zero_renders_full_when_the_lamp_state_is_unreadable);
    RUN_TEST(test_explicit_brightness_ignores_the_lamp);
    RUN_TEST(test_render_reports_nothing_once_the_notification_expires);
    RUN_TEST(test_double_init_returns_invalid_state);
    RUN_TEST(test_calls_before_init_fail_gracefully);
    RUN_TEST(test_effect_name_round_trip);
    RUN_TEST(test_priority_and_effect_bounds_validation);
    RUN_TEST(test_duration_clamped_to_max_30s);
    RUN_TEST(test_lowest_priority_number_wins_display);
    RUN_TEST(test_same_priority_replaces_existing_slot_in_place);
    RUN_TEST(test_four_slots_capacity_and_expiry_reclaim);
    RUN_TEST(test_expiry_falls_back_to_next_priority_and_persistent_survives);
    RUN_TEST(test_stop_notification_single_and_clear_all);
    RUN_TEST(test_render_solid_brightness_scaling);
    RUN_TEST(test_render_wipe_progresses_across_ring_and_holds);
    RUN_TEST(test_render_flash_turns_off_within_each_period);
    RUN_TEST(test_render_pulse_modulates_over_time);
    return UNITY_END();
}
