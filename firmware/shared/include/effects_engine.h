// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Effects Engine
 *
 * Core effects engine providing the public API for all LED control.
 * This module is the single point of contact for any interface
 * (Web UI, MQTT, Zigbee, REST API, physical button) to control
 * the LED output.
 *
 * Architecture:
 *   - Callers set the desired state via the API.
 *   - A FreeRTOS task renders the active effect at ~30 FPS.
 *   - Thread-safe: all state access is mutex-protected.
 *   - The engine owns rendering; callers never touch the LED strip directly.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "led_strip.h"
#include "rgbw_types.h"
#include "lamp_boot_power.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Effect IDs — see docs/software-requirements.md §3.3
 * ========================================================================= */

typedef enum {
    EFFECT_SOLID = 0,
    EFFECT_BREATHING,
    EFFECT_COLOR_CYCLE,
    EFFECT_SPARKLE,
    EFFECT_CANDLE,
    EFFECT_ALERT,
    EFFECT_RAW,           /* API-only: user-supplied per-pixel data */
    EFFECT_COUNT          /* sentinel — must be last */
} effect_id_t;

/** Number of user-visible effects (excludes EFFECT_RAW). */
#define EFFECT_VISIBLE_COUNT  EFFECT_RAW

/* Warm-white brightness boost levels.
 * Blends a small amount of warm-tinted RGB into pixels that use the
 * dedicated W channel, supplementing the white die with the idle RGB
 * dies for increased brightness at minimal color shift. */
typedef enum {
    WW_BOOST_OFF    = 0,   /**< No boost — W channel only               */
    WW_BOOST_LOW    = 1,   /**< Subtle:  ~10% RGB supplement             */
    WW_BOOST_MEDIUM = 2,   /**< Balanced: ~20% RGB supplement            */
    WW_BOOST_HIGH   = 3,   /**< Maximum: ~30% RGB supplement             */
    WW_BOOST_COUNT         /**< sentinel                                 */
} ww_boost_level_t;



/* =========================================================================
 * Engine Configuration (set once at init, not changeable at runtime)
 * ========================================================================= */

typedef struct {
    led_strip_handle_t led_strip;   /**< Initialised LED strip handle */
    uint16_t           num_leds;    /**< Number of LEDs on the strip  */
    /**
     * Power-on behavior (REQ §9.1), applied to the NVS-restored on/off state
     * inside effects_engine_init() — i.e. before any frame can be rendered.
     * Zero-initialised = LAMP_BOOT_POWER_RESTORE, so callers that do not
     * care keep the old "restore last state" behaviour.
     *
     * BUG-245: applying the override after effects_engine_start() is too
     * late — the priority-5 render task pushes the restored (lit) frame
     * before the caller runs again, so "Always Off" still flashed the lamp.
     */
    lamp_boot_power_t  boot_power;
} effects_engine_config_t;

/* =========================================================================
 * Effect State (the full runtime state, changeable at any time)
 * ========================================================================= */

typedef struct {
    bool           on;          /**< Master on/off                        */
    effect_id_t    effect;      /**< Active effect                        */
    uint8_t        speed;       /**< Effect speed      (0=slowest, 255=fastest) */
    uint8_t        intensity;   /**< Effect intensity  (0=subtle,  255=max)     */
    rgbw_color_t   color1;      /**< Primary color                        */
    rgbw_color_t   color2;      /**< Secondary color                      */
    uint8_t        brightness;  /**< Global brightness (0–255)            */
    uint16_t       mireds;      /**< Color temperature (0 if pure RGB)    */
    ww_boost_level_t ww_boost;  /**< Warm-white boost level               */
} effects_state_t;

/* =========================================================================
 * Effect Metadata — per-effect parameter rules for UI enforcement
 *
 * Speed and intensity are fixed per effect (not user-adjustable).
 * Colour mutability tells UIs whether to expose the colour picker.
 * Brightness is always user-adjustable (not in this struct).
 * ========================================================================= */

typedef struct {
    uint8_t speed;                /**< Fixed speed for this effect          */
    uint8_t intensity;            /**< Fixed intensity for this effect      */
    bool    color_user_settable;  /**< true = user can change color1       */
} effect_meta_t;

/** Return the metadata for an effect (speed, intensity, colour rules). */
const effect_meta_t *effects_engine_get_meta(effect_id_t id);

/* =========================================================================
 * Public API
 * ========================================================================= */

/**
 * Initialise the effects engine.  Must be called before any other API.
 * Does NOT start the render task — call effects_engine_start() for that.
 */
esp_err_t effects_engine_init(const effects_engine_config_t *config);

/** Start the background render task (~30 FPS). */
esp_err_t effects_engine_start(void);

/** Stop the render task and turn off all LEDs. */
esp_err_t effects_engine_stop(void);

/* ---- Transition limits ---- */

/** Maximum cross-fade transition duration (milliseconds). */
#define FX_TRANSITION_MAX_MS  10000

/* ---- Full state ---- */

/** Atomically replace the entire effect state. */
esp_err_t effects_engine_set_state(const effects_state_t *state);

/**
 * Atomically replace the entire effect state with a cross-fade transition.
 * The render loop will linearly interpolate per-pixel RGBW values from
 * the current output to the new effect's output over @p transition_ms.
 * Interpolation happens in linear (pre-gamma) space for correct blending.
 *
 * @param state          New target state.
 * @param transition_ms  Fade duration in milliseconds (0 = instant, clamped
 *                       to FX_TRANSITION_MAX_MS).
 */
esp_err_t effects_engine_set_state_with_transition(const effects_state_t *state,
                                                    uint16_t transition_ms);

/** Atomically read the current effect state. */
esp_err_t effects_engine_get_state(effects_state_t *out_state);

/* ---- Convenience setters (each is atomic) ---- */

esp_err_t effects_engine_set_on(bool on);
esp_err_t effects_engine_set_effect(effect_id_t effect);
esp_err_t effects_engine_set_speed(uint8_t speed);
esp_err_t effects_engine_set_intensity(uint8_t intensity);
esp_err_t effects_engine_set_color1(rgbw_color_t color);
esp_err_t effects_engine_set_color2(rgbw_color_t color);

esp_err_t effects_engine_set_brightness(uint8_t brightness);

/* ---- Raw pixel control (EFFECT_RAW mode) ---- */

/**
 * Set per-pixel RGBW values and switch to EFFECT_RAW mode.
 * The pixels array is copied into an internal buffer.  The running
 * effect is paused (not destroyed).  Any subsequent set_state() or
 * set_effect() call restores the previous effect and clears raw data.
 *
 * @param pixels  Array of num_leds rgbw_color_t values (sequential), or
 *                a partial array if count < num_leds (remaining LEDs hold
 *                their previous value).
 * @param count   Number of pixel entries in the array.
 * @return ESP_OK on success.
 */
esp_err_t effects_engine_set_raw_pixels(const rgbw_color_t *pixels, uint16_t count);

/**
 * Set a single raw pixel by index and switch to EFFECT_RAW mode.
 * Other pixels retain their current value.
 */
esp_err_t effects_engine_set_raw_pixel(uint16_t index, rgbw_color_t color);

/**
 * Read the current rendered pixel output (pre-pipeline values from the
 * effect or raw buffer).  Useful for reading live effect output.
 *
 * Always returns a single complete frame: the render loop builds each frame
 * in a private buffer and publishes it in one step under the same mutex this
 * read takes, so the result is never a mixture of two frames.
 *
 * The frame returned is the most recent one the render loop has finished, so
 * it can lag a just-issued state or raw-pixel write by up to one frame
 * (~33 ms at 30 FPS) — the write lands in the engine's state, and the next
 * render publishes it.
 *
 * @param out_pixels  Caller-allocated buffer for num_leds entries.
 * @param num_leds    Size of the output buffer.
 * @return ESP_OK on success.
 */
esp_err_t effects_engine_get_rendered_pixels(rgbw_color_t *out_pixels, uint16_t num_leds);

/**
 * Read the raw pixel buffer as last written by the API (BUG-316).
 *
 * This is the buffer effects_engine_set_raw_pixels() and
 * effects_engine_set_raw_pixel() write into, copied under the same mutex, so
 * it is independent of the render tick: a call made straight after a raw write
 * returns exactly what was written, where effects_engine_get_rendered_pixels()
 * can still return the frame before it. It is the engine's input, not a
 * measurement of the LEDs — brightness, the thermal cap and gamma are applied
 * later, and in effect mode the buffer holds whatever the last raw write left.
 *
 * @param out_pixels  Caller-allocated buffer for num_leds entries.
 * @param num_leds    Size of the output buffer.
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG on a NULL buffer or before init.
 */
esp_err_t effects_engine_get_raw_pixels(rgbw_color_t *out_pixels, uint16_t num_leds);

/** Return true if the engine is currently in EFFECT_RAW mode. */
bool effects_engine_is_raw_mode(void);

#if CONFIG_SMARTLAMP_TEST_API
/**
 * Read the last frame actually sent to the strip: post-blend (crossfade),
 * post-brightness/thermal-cap, post-gamma (BUG-125).
 *
 * Unlike effects_engine_get_rendered_pixels(), which returns the pre-blend
 * effect buffer, this observes the downstream output — the only place an
 * in-flight transition's intermediate values are visible.
 *
 * The render loop writes the frame without holding the state mutex, so a
 * copy taken mid-render may straddle two consecutive frames. During a
 * monotonic fade adjacent frames bound each other, so per-channel values
 * remain within the transition's endpoints — sufficient for test assertions.
 *
 * @param out_pixels  Caller-allocated buffer for num_leds entries.
 * @param num_leds    Size of the output buffer.
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE before the engine started.
 */
esp_err_t effects_engine_get_output_pixels(rgbw_color_t *out_pixels, uint16_t num_leds);
#endif

/* ---- OTA transfer cap (BUG-18 / BUG-11, REQ §10.4) ---- */

/**
 * Set the OTA transfer render cap (0.0–1.0; values outside are clamped).
 *
 * Applied multiplicatively in the render path alongside the thermal cap,
 * without touching the user-visible brightness — exactly how thermal
 * capping dims. A firmware's OTA download hooks call this with ≤0.20 in
 * transfer_start_cb (flash writes stall the CPU and lit LEDs keep heating,
 * REQ §10.4) and 1.0 in transfer_end_cb, which the download engine fires
 * on EVERY terminal outcome — success, error, or cancel.
 *
 * Default is 1.0 (no cap). Safe to call whether or not the engine is
 * initialised or running.
 */
void effects_engine_set_transfer_cap(float cap);

/** Current OTA transfer render cap (1.0 when no transfer is active). */
float effects_engine_get_transfer_cap(void);

/* ---- Name lookups ---- */

/** Return a human-readable effect name, or "Unknown" for invalid IDs. */
const char *effects_engine_effect_name(effect_id_t id);





#ifdef __cplusplus
}
#endif
