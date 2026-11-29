// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Notification Manager
 *
 * Fire-and-forget notification overlay for smart home automations.
 * Notifications temporarily override the active effect/raw pixel output
 * with a colored alert (solid, pulse, flash, or wipe).
 *
 * Features:
 *   - 4 priority slots (1–254, lower = higher priority)
 *   - Auto-timeout (0–30 seconds, 0 = persistent)
 *   - Same-priority POST replaces existing slot
 *   - Lowest active priority wins display
 *   - Underlying effect continues running, not disrupted
 *
 * Integration:
 *   This module is custom-wifi only. It integrates into the shared
 *   effects engine via a weak-symbol render hook, the same pattern
 *   used by thermal_manager.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "rgbw_types.h"

#ifdef __cplusplus
extern "C" {
#endif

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
    rgbw_color_t     color;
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
                                    rgbw_color_t color,
                                    notify_effect_t effect,
                                    uint8_t brightness,
                                    uint32_t duration_ms);

/** Clear a specific notification by priority. Returns ESP_ERR_NOT_FOUND if no match. */
esp_err_t notification_manager_clear(uint8_t priority);

/** Clear all active notifications. */
esp_err_t notification_manager_clear_all(void);

/** Return true if any notification is currently active (not expired). */
bool notification_manager_is_active(void);

/** Return the number of active (non-expired) notification slots. */
int notification_manager_active_count(void);

/**
 * Get a copy of all slots for API reporting.
 * @param out_slots  Caller-allocated array of NOTIFY_MAX_SLOTS entries.
 * @return Number of active slots copied.
 */
int notification_manager_get_slots(notify_slot_t *out_slots);

/**
 * Render the highest-priority active notification into the pixel buffer.
 * Called by the effects engine render loop each frame.
 *
 * @param pixels    Output pixel buffer (num_leds entries).
 * @param num_leds  Number of LEDs.
 * @param frame     Monotonically increasing frame counter.
 * @return true if a notification was rendered (caller should use this output),
 *         false if no notification is active (caller should use normal effect).
 */
bool notification_manager_render(rgbw_color_t *pixels,
                                  uint16_t num_leds,
                                  uint32_t frame);

/** Convert effect name string to enum. Returns -1 on invalid name. */
int notification_effect_from_name(const char *name);

/** Convert effect enum to name string. */
const char *notification_effect_name(notify_effect_t fx);

#ifdef __cplusplus
}
#endif
