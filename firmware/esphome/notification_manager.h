// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Notification Manager (ESPHome Copy)
 *
 * Fire-and-forget notification overlay for smart home automations.
 * Notifications temporarily override the active light output with a
 * colored alert (solid, pulse, flash, or wipe).
 *
 * Features:
 *   - 4 priority slots (1–254, lower = higher priority)
 *   - Auto-timeout (0–30 seconds, 0 = persistent)
 *   - Same-priority POST replaces existing slot
 *   - Lowest active priority wins display
 *
 * This is a standalone copy for ESPHome. The canonical version lives
 * in firmware/custom-wifi/src/notification_manager.h. Changes must
 * be mirrored manually.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * RGBW Type (self-contained — no dependency on shared component)
 * ========================================================================= */

typedef struct {
    uint8_t r, g, b, w;
} notify_rgbw_t;

/* =========================================================================
 * Constants
 * ========================================================================= */

#define NOTIFY_MAX_SLOTS      4
#define NOTIFY_MAX_DURATION_MS 30000
#define NOTIFY_PRIORITY_MIN   1
#define NOTIFY_PRIORITY_MAX   254
#define NOTIFY_PRIORITY_DEFAULT 100

/* =========================================================================
 * Types
 * ========================================================================= */

typedef enum {
    NOTIFY_FX_SOLID = 0,   /**< Static fill with color                   */
    NOTIFY_FX_PULSE,       /**< Sine-wave brightness modulation (~2 Hz)  */
    NOTIFY_FX_FLASH,       /**< Hard on/off blink (~3 Hz)                */
    NOTIFY_FX_WIPE,        /**< Color sweeps around the ring, then holds */
    NOTIFY_FX_COUNT,
} notify_effect_t;

typedef struct {
    bool             active;
    uint8_t          priority;      /**< 1–254, lower = higher priority   */
    notify_rgbw_t    color;
    notify_effect_t  effect;
    uint8_t          brightness;    /**< 0 = use lamp brightness, 1–255   */
    uint32_t         duration_ms;   /**< 0 = persistent, max 30000       */
    uint32_t         start_tick;    /**< FreeRTOS tick when activated     */
} notify_slot_t;

/* =========================================================================
 * Public API
 * ========================================================================= */

/** Initialise the notification manager (call once at startup). */
esp_err_t notification_manager_init(void);

/**
 * Set or replace a notification slot.
 * If a slot with the same priority exists, it is replaced.
 * If all 4 slots are full with different priorities, returns ESP_ERR_NO_MEM.
 */
esp_err_t notification_manager_set(uint8_t priority,
                                    notify_rgbw_t color,
                                    notify_effect_t effect,
                                    uint8_t brightness,
                                    uint32_t duration_ms);

/** Clear a specific notification by priority. Returns ESP_ERR_NOT_FOUND if no match. */
esp_err_t notification_manager_clear(uint8_t priority);

/** Clear all active notifications. */
esp_err_t notification_manager_clear_all(void);

/** Return true if any notification is currently active (not expired). */
bool notification_manager_is_active(void);

/**
 * Render the highest-priority active notification into a pixel buffer.
 *
 * The pixels come out scaled by the notification's brightness, and that is
 * the only brightness the caller applies besides the thermal/OTA caps
 * (EH-09; custom-wifi's CW-13 rule): an explicit 1–255 is used as given,
 * and 0 ("use lamp brightness") follows the lamp while it is on and renders
 * at full while it is off — an off lamp has no current brightness, and an
 * alert must still be seen.
 *
 * @param pixels          Output pixel buffer (num_leds × 4 bytes, RGBW order).
 * @param num_leds        Number of LEDs.
 * @param lamp_brightness The user's brightness (0–255) while the lamp is on;
 *                        0 while it is off.
 * @return true if a notification was rendered, false if no notification is active.
 */
bool notification_manager_render(uint8_t *pixels, uint16_t num_leds,
                                 uint8_t lamp_brightness);

/** Convert effect name string to enum. Returns -1 on invalid name. */
int notification_effect_from_name(const char *name);

/** Convert effect enum to name string. */
const char *notification_effect_name(notify_effect_t fx);

#ifdef __cplusplus
}
#endif
