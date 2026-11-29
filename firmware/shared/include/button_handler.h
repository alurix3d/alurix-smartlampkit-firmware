// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Button Handler
 *
 * Gestures:
 *   Short press  (< 500ms):    Toggle on/off
 *   10s hold:                  Factory reset (erase NVS + otadata, reboot)
 *
 * Runs as a dedicated FreeRTOS task.
 *
 * BUG-166: the Zigbee firmware used to carry its own hand-written copy of this
 * state machine (zigbee/src/main.c `button_task`). The two drifted in polling
 * interval and were tested asymmetrically — the shared copy has seven host
 * tests (BUG-54), the Zigbee copy had none at any layer. The hooks below exist
 * so one tested state machine can serve every firmware: the *gesture* is
 * shared, and only what a press MEANS to that firmware differs.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Per-firmware behaviour attached to the shared gestures.
 *
 * Every member is optional; a NULL member is simply skipped, which is what
 * makes button_handler_start() (custom-wifi, ESPHome) behave exactly as it
 * always has.
 */
typedef struct {
    /**
     * A short press has just toggled the lamp; `on` is the NEW state.
     *
     * The effects engine has already been updated — this is for mirroring the
     * change into a protocol's own shadow of it. Zigbee writes the ZCL OnOff
     * attribute here so the coordinator learns a physical press happened.
     */
    void (*on_toggle)(bool on);

    /**
     * The 10-second hold has fired, NVS/LittleFS/otadata are already erased,
     * and the device is about to restart.
     *
     * For radio stacks that keep their own store outside NVS — Zigbee's
     * `zb_storage`, cleared by esp_zb_factory_reset(). Deliberately called
     * AFTER the erase: esp_zb_factory_reset() triggers its own restart, and
     * calling it first would cut the erase short. May or may not return; the
     * handler restarts anyway if it does.
     */
    void (*on_factory_reset)(void);
} button_handler_hooks_t;

/**
 * Start the button handler task with no firmware-specific behaviour.
 * Must be called after GPIO and effects engine are initialized.
 */
esp_err_t button_handler_start(void);

/**
 * Start the button handler task with firmware-specific hooks.
 *
 * @param hooks Borrowed for the lifetime of the task — the caller must keep
 *              it alive (a static/const struct is the intended usage). NULL is
 *              equivalent to button_handler_start().
 */
esp_err_t button_handler_start_with_hooks(const button_handler_hooks_t *hooks);

/**
 * Inject a synthetic button press of `hold_ms` (BUG-166, test-API builds only).
 *
 * DEFINED ONLY when CONFIG_SMARTLAMP_TEST_API=y — declared unconditionally so
 * the serial console's TEST:* dispatch compiles without sdkconfig ordering
 * games; the only caller is already inside a test-API guard.
 *
 * The press is injected at the gesture state machine, not at the pin: this
 * exercises debounce, the toggle, and everything downstream of it, and
 * deliberately does NOT exercise the GPIO, pull-up or contact bounce — those
 * stay manual (TC-BTN-01/02/04).
 *
 * `hold_ms` is CLAMPED below the factory-reset threshold. A serial command
 * must never be able to erase a board and drop it out of its Zigbee network;
 * testing the 10 s hold requires a real finger.
 */
void button_handler_sim_press(uint32_t hold_ms);

#ifdef __cplusplus
}
#endif
