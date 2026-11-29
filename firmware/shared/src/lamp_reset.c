// SPDX-License-Identifier: GPL-3.0-only
#include "lamp_reset.h"
#include "event_log.h"
#include "effects_engine.h"
#include "status_led.h"
#include "lamp_gpio.h"
#include "driver/gpio.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Weak, so referencing it does not link the status-LED driver into a
 * firmware that has no other use for it. A strong reference pulled in
 * status_led.c and, through it, FreeRTOS timers.c — whose real
 * xTimerCreateTimerTask() replaces ESP-IDF's weak stub and adds ~1.4 KB of
 * timer service to the setup portal's test-API build, which links this file
 * through event_log.c's button simulation and button_handler.c. */
extern void status_led_stop(void) __attribute__((weak));

void lamp_factory_erase_all(const char *log_tag, const char *reason) {
    event_log_write(log_tag, "Factory reset: %s", reason);
    effects_engine_set_on(false);
    /* SH-14: the status-LED timer rewrites this GPIO every 50 ms; left
     * running it garbles the blink below. Nothing restarts it — every
     * caller ends in esp_restart(). */
    if (status_led_stop) {
        status_led_stop();
    }

    // Rapid status LED flash: 10 cycles at 100ms on/off
    gpio_set_direction(LAMP_GPIO_STATUS_LED, GPIO_MODE_OUTPUT);
    for (int i = 0; i < 10; i++) {
        gpio_set_level(LAMP_GPIO_STATUS_LED, 1);
        vTaskDelay(pdMS_TO_TICKS(100));
        gpio_set_level(LAMP_GPIO_STATUS_LED, 0);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    lamp_factory_erase_storage();
}

_Noreturn void lamp_factory_reset(const char *log_tag, const char *reason) {
    lamp_factory_erase_all(log_tag, reason);
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
