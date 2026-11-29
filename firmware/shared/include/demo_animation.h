// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Factory Demo Animation
 *
 * RGBW color wipe for first-boot / unprovisioned state (§9.5).
 * Serves as both a visual setup indicator and an FCT validation tool.
 */

#pragma once

#include "esp_err.h"
#include "led_strip.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Start the demo animation on the LED ring.
 * Runs a circular RGBW wipe until stopped.
 * This function creates a FreeRTOS task and returns immediately.
 *
 * @param strip    Initialized LED strip handle
 * @param num_leds Number of LEDs
 */
esp_err_t demo_animation_start(led_strip_handle_t strip, uint16_t num_leds);

/**
 * Stop the demo animation and clear all LEDs.
 * Blocks until the demo task has exited, so the caller owns the strip when this
 * returns, for about one frame normally and 500 ms at most. Returns at once if
 * no demo is running. Never call it from the demo task itself.
 */
void demo_animation_stop(void);

/**
 * Play the first-connection celebration animation synchronously.
 * Must be called AFTER the effects engine render task is STOPPED —
 * the caller is responsible for stop/start around this call.
 *
 * ⚠️  SYNC WARNING — This animation must be visually identical across all
 *     three firmwares.  See firmware/shared/src/demo_animation.c for the
 *     canonical implementation and firmware/esphome/smart-lamp.yaml for
 *     the ESPHome mirror.  If you change one, update the other!
 * 
 * Sequence (all at 50% brightness):
 *   1. ~600ms warm white color wipe (LED 0 → N)
 *   2. ~500ms rainbow color wipe (LED 0 → N, HSV-distributed)
 *   3. 500ms blackout
 *   4. 800ms warm white flash, then off
 *
 * @param strip    Initialized LED strip handle
 * @param num_leds Number of LEDs
 */
void demo_animation_first_connect_wipe(led_strip_handle_t strip, uint16_t num_leds);

#ifdef __cplusplus
}
#endif
