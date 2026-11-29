// SPDX-License-Identifier: GPL-3.0-only
/**
 * Host tests for the factory-reset status-LED blink (SH-14).
 *
 * lamp_factory_erase_all() blinks the status LED ten times by driving its
 * GPIO directly, while status_led.c's 50 ms software timer drives the same
 * GPIO from its own pattern. Left running, the timer overwrote the blink —
 * a SOLID pattern (Wi-Fi connected) kept the LED lit through the "off"
 * halves, OFF kept it dark through the "on" halves — so the one piece of
 * feedback a 10-second hold gives was garbled.
 *
 * Both real modules are compiled here. vTaskDelay() fires the timer callback
 * for every 50 ms that passes while the timer runs, the way the timer task
 * would, and gpio_set_level() records what the pin was driven to.
 */

#include "unity.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* ── FreeRTOS / GPIO / system surface ───────────────────────────────────── */

#define pdMS_TO_TICKS(ms) (ms)
#define pdTRUE 1
#define pdPASS 1

typedef enum { GPIO_MODE_OUTPUT = 2 } gpio_mode_t;
typedef enum { GPIO_PULLUP_DISABLE = 0 } gpio_pullup_t;
typedef enum { GPIO_PULLDOWN_DISABLE = 0 } gpio_pulldown_t;
typedef enum { GPIO_INTR_DISABLE = 0 } gpio_int_type_t;
typedef struct {
    uint64_t        pin_bit_mask;
    gpio_mode_t     mode;
    gpio_pullup_t   pull_up_en;
    gpio_pulldown_t pull_down_en;
    gpio_int_type_t intr_type;
} gpio_config_t;

#include "esp_err.h"
#include "freertos/timers.h"
#include "lamp_gpio.h"

esp_err_t gpio_config(const gpio_config_t *cfg);
esp_err_t gpio_set_direction(int pin, gpio_mode_t mode);
esp_err_t gpio_set_level(int pin, uint32_t level);
void vTaskDelay(uint32_t ticks);
void esp_restart(void);

#define MAX_WRITES 256
static int  s_levels[MAX_WRITES];
static int  s_nlevels;
static bool s_timer_running;
static int  s_timer_stops;
static TimerCallbackFunction_t s_timer_cb;
static uint32_t s_timer_carry_ms;

esp_err_t gpio_config(const gpio_config_t *cfg) { (void)cfg; return ESP_OK; }
esp_err_t gpio_set_direction(int pin, gpio_mode_t mode) { (void)pin; (void)mode; return ESP_OK; }
esp_err_t gpio_set_level(int pin, uint32_t level)
{
    if (pin == LAMP_GPIO_STATUS_LED && s_nlevels < MAX_WRITES) {
        s_levels[s_nlevels++] = (int)level;
    }
    return ESP_OK;
}

TimerHandle_t xTimerCreate(const char *name, uint32_t period_ticks,
                           int auto_reload, void *timer_id,
                           TimerCallbackFunction_t callback)
{
    (void)name; (void)period_ticks; (void)auto_reload; (void)timer_id;
    s_timer_cb = callback;
    return (TimerHandle_t)&s_timer_cb;
}
int xTimerStart(TimerHandle_t t, uint32_t ticks) { (void)t; (void)ticks; s_timer_running = true; return pdPASS; }
int xTimerStop(TimerHandle_t t, uint32_t ticks)
{
    (void)t; (void)ticks;
    s_timer_running = false;
    s_timer_stops++;
    return pdPASS;
}

/* The timer task's view of time passing: one callback per 50 ms. */
void vTaskDelay(uint32_t ticks)
{
    s_timer_carry_ms += ticks;
    while (s_timer_carry_ms >= 50) {
        s_timer_carry_ms -= 50;
        if (s_timer_running && s_timer_cb) s_timer_cb((TimerHandle_t)&s_timer_cb);
    }
}

void esp_restart(void) {}

/* ── Collaborators lamp_reset.c calls ───────────────────────────────────── */

static int s_erase_storage_calls;
void event_log_write(const char *tag, const char *fmt, ...) { (void)tag; (void)fmt; }
esp_err_t effects_engine_set_on(bool on) { (void)on; return ESP_OK; }
void lamp_factory_erase_storage(void) { s_erase_storage_calls++; }

/* ── The modules under test ─────────────────────────────────────────────── */

#include "status_led.c"
#include "lamp_reset.c"

void setUp(void)
{
    s_nlevels = 0;
    s_timer_running = false;
    s_timer_stops = 0;
    s_timer_carry_ms = 0;
    s_erase_storage_calls = 0;
    atomic_store(&s_stopped, false);
    s_timer = NULL;
}

void tearDown(void) {}

static void assert_clean_blink(void)
{
    /* Ten on/off pairs, exactly as lamp_factory_erase_all() writes them,
     * with nothing from the pattern timer in between. */
    TEST_ASSERT_EQUAL_INT(20, s_nlevels);
    for (int i = 0; i < 20; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE((i % 2 == 0) ? 1 : 0, s_levels[i],
            "status-LED timer wrote over the factory-reset blink");
    }
    TEST_ASSERT_EQUAL_INT(1, s_erase_storage_calls);
}

void test_reset_blink_is_not_overwritten_by_a_solid_pattern(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, status_led_init());
    status_led_set_pattern(STATUS_LED_SOLID);
    vTaskDelay(200);              /* the pattern is live and driving the pin */
    TEST_ASSERT_GREATER_THAN_INT(0, s_nlevels);
    s_nlevels = 0;

    lamp_factory_erase_all("test", "hold");

    TEST_ASSERT_EQUAL_INT(1, s_timer_stops);
    assert_clean_blink();
}

void test_reset_blink_is_not_overwritten_by_the_off_pattern(void)
{
    /* What the audit PR first tried: switching the pattern to OFF still
     * leaves the timer writing 0 over every "on" half. */
    TEST_ASSERT_EQUAL(ESP_OK, status_led_init());
    status_led_set_pattern(STATUS_LED_OFF);
    s_nlevels = 0;

    lamp_factory_erase_all("test", "hold");

    assert_clean_blink();
}

void test_a_tick_already_due_at_stop_does_not_write(void)
{
    /* xTimerStop() is a queued command; the timer task can still run one
     * expiry that was already due. That callback must not touch the pin. */
    TEST_ASSERT_EQUAL(ESP_OK, status_led_init());
    status_led_set_pattern(STATUS_LED_SOLID);
    status_led_stop();
    s_nlevels = 0;
    s_timer_cb((TimerHandle_t)&s_timer_cb);
    TEST_ASSERT_EQUAL_INT(0, s_nlevels);
}

void test_reset_without_a_status_led_still_blinks(void)
{
    /* Zigbee links the shared module but never starts the timer. */
    lamp_factory_erase_all("test", "hold");
    TEST_ASSERT_EQUAL_INT(0, s_timer_stops);
    assert_clean_blink();
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_reset_blink_is_not_overwritten_by_a_solid_pattern);
    RUN_TEST(test_reset_blink_is_not_overwritten_by_the_off_pattern);
    RUN_TEST(test_a_tick_already_due_at_stop_does_not_write);
    RUN_TEST(test_reset_without_a_status_led_still_blinks);
    return UNITY_END();
}
