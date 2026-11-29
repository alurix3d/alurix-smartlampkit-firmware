// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Status LED Driver
 *
 * Controls the blue status LED (GPIO 18) with various
 * blink patterns to indicate device state (§8).
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    STATUS_LED_OFF,          /**< LED off (standby)                       */
    STATUS_LED_SOLID,        /**< Solid on (Wi-Fi connected, normal)      */
    STATUS_LED_SLOW_BLINK,   /**< 1 Hz blink (connecting to Wi-Fi)        */
    STATUS_LED_FAST_BLINK,   /**< 4 Hz blink (AP / captive portal mode)   */
    STATUS_LED_DOUBLE_FLASH, /**< Double flash (custom Wi-Fi heartbeat)   */
} status_led_pattern_t;

/**
 * Initialize the status LED GPIO and start the pattern driver.
 */
esp_err_t status_led_init(void);

/**
 * Set the active blink pattern. Thread-safe.
 */
void status_led_set_pattern(status_led_pattern_t pattern);

/**
 * Stop driving the LED for good, leaving the GPIO to the caller — the
 * factory-reset blink (SH-14), after which the device restarts. Safe to
 * call when status_led_init() never ran.
 */
void status_led_stop(void);

/**
 * Get the current blink pattern.
 */
status_led_pattern_t status_led_get_pattern(void);

#ifdef __cplusplus
}
#endif
