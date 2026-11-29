// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Status LED Driver
 *
 * Uses a FreeRTOS software timer to drive blink patterns
 * without wasting a full task stack.
 */

#include "status_led.h"
#include "lamp_gpio.h"

#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"
#include "driver/gpio.h"
#include "esp_log.h"

#include <stdatomic.h>

static const char *TAG = "status_led";

static TimerHandle_t s_timer = NULL;
static _Atomic status_led_pattern_t s_pattern = STATUS_LED_OFF;
static uint8_t s_step = 0;  /* sub-step within a pattern cycle */
static atomic_bool s_stopped = false;

/* ---- Pattern timing (each step = 50ms timer tick) ---- */

static void led_on(void)  { gpio_set_level(LAMP_GPIO_STATUS_LED, 1); }
static void led_off(void) { gpio_set_level(LAMP_GPIO_STATUS_LED, 0); }

static void timer_callback(TimerHandle_t xTimer)
{
    /* A tick already due when status_led_stop() ran must not write. */
    if (atomic_load(&s_stopped)) return;

    status_led_pattern_t pat = atomic_load(&s_pattern);
    s_step++;

    switch (pat) {
    case STATUS_LED_OFF:
        led_off();
        break;

    case STATUS_LED_SOLID:
        led_on();
        break;

    case STATUS_LED_SLOW_BLINK:
        /* 1 Hz = 500ms on, 500ms off → 10 steps on, 10 steps off */
        if (s_step <= 10) led_on(); else led_off();
        if (s_step >= 20) s_step = 0;
        break;

    case STATUS_LED_FAST_BLINK:
        /* 4 Hz = 125ms on, 125ms off → ~3 steps on, ~2 steps off */
        if (s_step <= 3) led_on(); else led_off();
        if (s_step >= 5) s_step = 0;
        break;

    case STATUS_LED_DOUBLE_FLASH:
        /* Brief double-flash then long off:
         *   ON 100ms, OFF 100ms, ON 100ms, OFF 1200ms (total ~1500ms) */
        if (s_step <= 2) led_on();
        else if (s_step <= 4) led_off();
        else if (s_step <= 6) led_on();
        else led_off();
        if (s_step >= 30) s_step = 0;
        break;
    }
}

esp_err_t status_led_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << LAMP_GPIO_STATUS_LED),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    led_off();

    /* Create a repeating software timer at 50ms intervals */
    s_timer = xTimerCreate("status_led", pdMS_TO_TICKS(50), pdTRUE, NULL, timer_callback);
    if (!s_timer) {
        ESP_LOGE(TAG, "Failed to create timer");
        return ESP_FAIL;
    }

    xTimerStart(s_timer, 0);
    ESP_LOGI(TAG, "Status LED initialized on GPIO %d", LAMP_GPIO_STATUS_LED);
    return ESP_OK;
}

void status_led_set_pattern(status_led_pattern_t pattern)
{
    atomic_store(&s_pattern, pattern);
    s_step = 0;
    ESP_LOGD(TAG, "Pattern changed to %d", pattern);
}

void status_led_stop(void)
{
    atomic_store(&s_stopped, true);
    if (s_timer != NULL) {
        xTimerStop(s_timer, pdMS_TO_TICKS(100));
    }
}

status_led_pattern_t status_led_get_pattern(void)
{
    return atomic_load(&s_pattern);
}
