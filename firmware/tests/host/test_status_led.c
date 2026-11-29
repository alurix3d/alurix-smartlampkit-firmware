// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Status LED Driver Host Unit Tests (SH-22)
 *
 * Compiles the real firmware/shared/src/status_led.c via #include with GPIO
 * and FreeRTOS software timer shims, verifying status_led_init(),
 * status_led_set_pattern(), status_led_get_pattern(), and the 50 ms
 * timer_callback() waveform across all five status_led_pattern_t modes.
 */

#include "unity.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "freertos/timers.h"   /* TimerHandle_t and the timer prototypes */

#define pdTRUE 1
#define pdMS_TO_TICKS(ms) (ms)

#define GPIO_MODE_OUTPUT        1
#define GPIO_PULLUP_DISABLE     0
#define GPIO_PULLDOWN_DISABLE   0
#define GPIO_INTR_DISABLE       0

typedef struct {
    uint64_t pin_bit_mask;
    int      mode;
    int      pull_up_en;
    int      pull_down_en;
    int      intr_type;
} gpio_config_t;

static gpio_config_t s_last_gpio_cfg;
static int           s_gpio_config_calls = 0;
static int           s_last_gpio_pin     = -1;
static int           s_last_gpio_level   = -1;
static int           s_level_history[64];
static int           s_level_history_len = 0;

static void gpio_config(const gpio_config_t *cfg)
{
    s_last_gpio_cfg = *cfg;
    s_gpio_config_calls++;
}

static void gpio_set_level(int pin, int level)
{
    s_last_gpio_pin = pin;
    s_last_gpio_level = level;
    if (s_level_history_len < (int)(sizeof(s_level_history) / sizeof(s_level_history[0]))) {
        s_level_history[s_level_history_len++] = level;
    }
}

static TimerHandle_t           s_mock_timer_handle = (TimerHandle_t)0x51ED;
static uint32_t                s_timer_period_ms   = 0;
static int                     s_timer_auto_reload = 0;
static TimerCallbackFunction_t s_timer_cb          = NULL;
static int                     s_timer_started     = 0;

static int                     s_timer_stopped     = 0;

TimerHandle_t xTimerCreate(const char *name, uint32_t period_ticks,
                           int auto_reload, void *timer_id,
                           TimerCallbackFunction_t cb)
{
    (void)name; (void)timer_id;
    s_timer_period_ms = period_ticks;
    s_timer_auto_reload = auto_reload;
    s_timer_cb = cb;
    return s_mock_timer_handle;
}

int xTimerStart(TimerHandle_t timer, uint32_t block_ticks)
{
    (void)timer; (void)block_ticks;
    s_timer_started++;
    return 1;
}

int xTimerStop(TimerHandle_t timer, uint32_t block_ticks)
{
    (void)timer; (void)block_ticks;
    s_timer_stopped++;
    return 1;
}

#include "status_led.c"

static void reset_history(void)
{
    s_level_history_len = 0;
    memset(s_level_history, 0, sizeof(s_level_history));
}

static void step_ticks(int n)
{
    for (int i = 0; i < n; i++) {
        timer_callback(s_timer);
    }
}

void setUp(void)
{
    s_gpio_config_calls = 0;
    s_last_gpio_pin = -1;
    s_last_gpio_level = -1;
    s_mock_timer_handle = (TimerHandle_t)0x51ED;
    s_timer_period_ms = 0;
    s_timer_auto_reload = 0;
    s_timer_cb = NULL;
    s_timer_started = 0;
    s_timer_stopped = 0;
    s_timer = NULL;
    atomic_store(&s_stopped, false);
    s_step = 0;
    atomic_store(&s_pattern, STATUS_LED_OFF);
    reset_history();
}

void tearDown(void) {}

void test_status_led_init_configures_gpio_and_starts_timer(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, status_led_init());
    TEST_ASSERT_EQUAL_INT(1, s_gpio_config_calls);
    TEST_ASSERT_EQUAL_UINT64((1ULL << LAMP_GPIO_STATUS_LED), s_last_gpio_cfg.pin_bit_mask);
    TEST_ASSERT_EQUAL_INT(GPIO_MODE_OUTPUT, s_last_gpio_cfg.mode);
    TEST_ASSERT_EQUAL_INT(LAMP_GPIO_STATUS_LED, s_last_gpio_pin);
    TEST_ASSERT_EQUAL_INT(0, s_last_gpio_level);
    TEST_ASSERT_EQUAL_UINT32(50, s_timer_period_ms);
    TEST_ASSERT_EQUAL_INT(pdTRUE, s_timer_auto_reload);
    TEST_ASSERT_EQUAL_INT(1, s_timer_started);
}

void test_status_led_init_fails_when_timer_create_fails(void)
{
    s_mock_timer_handle = NULL;
    TEST_ASSERT_EQUAL(ESP_FAIL, status_led_init());
    TEST_ASSERT_EQUAL_INT(0, s_timer_started);
}

void test_status_led_off_and_solid_patterns(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, status_led_init());

    status_led_set_pattern(STATUS_LED_SOLID);
    TEST_ASSERT_EQUAL(STATUS_LED_SOLID, status_led_get_pattern());
    reset_history();
    step_ticks(4);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(1, s_level_history[i]);
    }

    status_led_set_pattern(STATUS_LED_OFF);
    TEST_ASSERT_EQUAL(STATUS_LED_OFF, status_led_get_pattern());
    reset_history();
    step_ticks(4);
    for (int i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(0, s_level_history[i]);
    }
}

void test_status_led_slow_blink_1hz_duty_cycle(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, status_led_init());
    status_led_set_pattern(STATUS_LED_SLOW_BLINK);
    reset_history();

    /* 20 ticks = 1000ms cycle: first 10 ticks ON (500ms), next 10 ticks OFF (500ms),
     * then wraps back to ON on tick 21. */
    step_ticks(21);
    for (int i = 0; i < 10; i++) {
        TEST_ASSERT_EQUAL_INT(1, s_level_history[i]);
    }
    for (int i = 10; i < 20; i++) {
        TEST_ASSERT_EQUAL_INT(0, s_level_history[i]);
    }
    TEST_ASSERT_EQUAL_INT(1, s_level_history[20]);
}

void test_status_led_fast_blink_4hz_duty_cycle(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, status_led_init());
    status_led_set_pattern(STATUS_LED_FAST_BLINK);
    reset_history();

    /* 5 ticks = 250ms cycle: 3 ticks ON, 2 ticks OFF, wraps to ON on tick 6 */
    step_ticks(6);
    TEST_ASSERT_EQUAL_INT(1, s_level_history[0]);
    TEST_ASSERT_EQUAL_INT(1, s_level_history[1]);
    TEST_ASSERT_EQUAL_INT(1, s_level_history[2]);
    TEST_ASSERT_EQUAL_INT(0, s_level_history[3]);
    TEST_ASSERT_EQUAL_INT(0, s_level_history[4]);
    TEST_ASSERT_EQUAL_INT(1, s_level_history[5]);
}

void test_status_led_double_flash_pattern(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, status_led_init());
    status_led_set_pattern(STATUS_LED_DOUBLE_FLASH);
    reset_history();

    /* 30 ticks = 1500ms cycle:
     * steps 1..2:  ON
     * steps 3..4:  OFF
     * steps 5..6:  ON
     * steps 7..30: OFF
     * step 31 (wrap -> 1): ON */
    step_ticks(31);
    TEST_ASSERT_EQUAL_INT(1, s_level_history[0]);
    TEST_ASSERT_EQUAL_INT(1, s_level_history[1]);
    TEST_ASSERT_EQUAL_INT(0, s_level_history[2]);
    TEST_ASSERT_EQUAL_INT(0, s_level_history[3]);
    TEST_ASSERT_EQUAL_INT(1, s_level_history[4]);
    TEST_ASSERT_EQUAL_INT(1, s_level_history[5]);
    for (int i = 6; i < 30; i++) {
        TEST_ASSERT_EQUAL_INT(0, s_level_history[i]);
    }
    TEST_ASSERT_EQUAL_INT(1, s_level_history[30]);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_status_led_init_configures_gpio_and_starts_timer);
    RUN_TEST(test_status_led_init_fails_when_timer_create_fails);
    RUN_TEST(test_status_led_off_and_solid_patterns);
    RUN_TEST(test_status_led_slow_blink_1hz_duty_cycle);
    RUN_TEST(test_status_led_fast_blink_4hz_duty_cycle);
    RUN_TEST(test_status_led_double_flash_pattern);
    return UNITY_END();
}
