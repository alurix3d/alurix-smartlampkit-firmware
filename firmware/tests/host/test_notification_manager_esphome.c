// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — ESPHome notification overlay tests (EH-09)
 *
 * REQ §3.5: an HA automation's play_notification must light the lamp at the
 * brightness it asked for. The ESPHome build carries its own copy of the
 * notification manager (firmware/esphome/notification_manager.c, raw RGBW
 * bytes, no effects engine), so test_notification_manager.c — custom-wifi's
 * copy, CW-13 — does not cover it. These are the same cases against this
 * copy.
 *
 * The rule (CW-13, kept identical across firmwares): an explicit 1–255 is
 * used as given; 0 ("use lamp brightness") follows the lamp while it is on
 * and renders at full while it is off. The 33 ms interval in
 * alurix-smart-lamp-kit.yaml passes the lamp's brightness (0 when off) and
 * applies only the thermal/OTA cap after this, so the scale here is the
 * only brightness the notification gets.
 *
 * Before EH-09 the render always used 255 for brightness 0, and the
 * interval then wrote through the light's own colour correction: a
 * notification was dimmed a second time by the lamp's level, and was black
 * whenever the lamp was off.
 *
 * notification_manager.c is compiled in via #include, the pattern
 * test_notification_manager.c uses: the mock freertos/task.h is empty, so
 * the tick source is defined here, where the test controls it.
 */

#include "unity.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define portTICK_PERIOD_MS 1

static uint32_t s_mock_ticks = 0;
static uint32_t xTaskGetTickCount(void) { return s_mock_ticks; }

#include "notification_manager.c"

#define N_LEDS 11

static const notify_rgbw_t RED = { .r = 200, .g = 0, .b = 0, .w = 40 };
static uint8_t s_px[N_LEDS * 4];

void setUp(void)
{
    static bool initialised = false;
    if (!initialised) {
        TEST_ASSERT_EQUAL(ESP_OK, notification_manager_init());
        initialised = true;
    }
    notification_manager_clear_all();
    s_mock_ticks = 1000;
    memset(s_px, 0, sizeof(s_px));
}

void tearDown(void) {}

static void assert_all_pixels_scaled_by(uint8_t bri)
{
    for (int i = 0; i < N_LEDS; i++) {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(scale8(RED.r, bri), s_px[i * 4 + 0],
            "red channel not scaled by the expected brightness");
        TEST_ASSERT_EQUAL_UINT8(0, s_px[i * 4 + 1]);
        TEST_ASSERT_EQUAL_UINT8(0, s_px[i * 4 + 2]);
        TEST_ASSERT_EQUAL_UINT8(scale8(RED.w, bri), s_px[i * 4 + 3]);
    }
}

void test_brightness_zero_follows_the_lamp_while_it_is_on(void)
{
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_SOLID, 0, 0));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 100));
    assert_all_pixels_scaled_by(100);
}

void test_brightness_zero_renders_full_while_the_lamp_is_off(void)
{
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_SOLID, 0, 0));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    assert_all_pixels_scaled_by(255);
}

void test_explicit_brightness_ignores_the_lamp(void)
{
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_SOLID, 50, 0));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 200));
    assert_all_pixels_scaled_by(50);

    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    assert_all_pixels_scaled_by(50);
}

void test_highest_priority_slot_wins(void)
{
    const notify_rgbw_t BLUE = { .r = 0, .g = 0, .b = 200, .w = 0 };
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(20, BLUE, NOTIFY_FX_SOLID, 255, 0));
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_set(10, RED, NOTIFY_FX_SOLID, 50, 0));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    assert_all_pixels_scaled_by(50);

    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_clear(10));
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    TEST_ASSERT_EQUAL_UINT8(scale8(200, 255), s_px[2]);
}

void test_render_reports_nothing_once_the_notification_expires(void)
{
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_SOLID, 0, 500));
    s_mock_ticks += 499;
    TEST_ASSERT_TRUE(notification_manager_render(s_px, N_LEDS, 0));
    s_mock_ticks += 1;
    TEST_ASSERT_FALSE(notification_manager_render(s_px, N_LEDS, 0));
    TEST_ASSERT_FALSE(notification_manager_is_active());
}

void test_clear_all_ends_a_persistent_notification(void)
{
    TEST_ASSERT_EQUAL(ESP_OK,
        notification_manager_set(10, RED, NOTIFY_FX_PULSE, 0, 0));
    TEST_ASSERT_TRUE(notification_manager_is_active());
    TEST_ASSERT_EQUAL(ESP_OK, notification_manager_clear_all());
    TEST_ASSERT_FALSE(notification_manager_render(s_px, N_LEDS, 0));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_brightness_zero_follows_the_lamp_while_it_is_on);
    RUN_TEST(test_brightness_zero_renders_full_while_the_lamp_is_off);
    RUN_TEST(test_explicit_brightness_ignores_the_lamp);
    RUN_TEST(test_highest_priority_slot_wins);
    RUN_TEST(test_render_reports_nothing_once_the_notification_expires);
    RUN_TEST(test_clear_all_ends_a_persistent_notification);
    return UNITY_END();
}
