// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Effects Engine Internal Header
 *
 * Shared types and utilities used by effects_engine.c and effects_impl.c.
 * NOT part of the public API — external callers should use effects_engine.h.
 */

#pragma once

#include "effects_engine.h"

/* =========================================================================
 * Render Function Type
 *
 * Every effect implements this signature.  The engine calls the active
 * effect's render function once per frame (~30 FPS).
 *
 *   pixels   — output buffer, num_leds entries, pre-zeroed each frame
 *   num_leds — number of LEDs
 *   state    — snapshot of the current effect state (read-only)
 *   frame    — monotonically increasing frame counter
 *   work     — persistent scratch buffer (num_leds bytes), zeroed on
 *              effect change so effects can use it for state that must
 *              survive across frames (e.g. fire heat array)
 * ========================================================================= */

typedef void (*effect_fn_t)(rgbw_color_t       *pixels,
                            uint16_t            num_leds,
                            const effects_state_t *state,
                            uint32_t            frame,
                            uint8_t            *work,
                            uint16_t            work_size);



/* =========================================================================
 * Utility Functions (implemented in effects_impl.c)
 * ========================================================================= */

/** 8-bit sine: returns 0–255 with 128 as the zero-crossing. */
uint8_t fx_sin8(uint8_t theta);

/** Scale a uint8_t by a uint8_t factor:  (val * (scale+1)) >> 8
 *  The +1 ensures full-range output: fx_scale8(255,255) = 255, not 254. */
static inline uint8_t fx_scale8(uint8_t val, uint8_t scale)
{
    return ((uint16_t)val * ((uint16_t)scale + 1)) >> 8;
}


/** Convert HSV (each 0–255) to an RGB colour (W channel = 0). */
rgbw_color_t fx_hsv_to_rgbw(uint8_t h, uint8_t s, uint8_t v);

/**
 * Effective render brightness after the multiplicative caps (BUG-18/BUG-11).
 *
 * Combines the user brightness with the thermal cap (thermal_manager) and
 * the OTA transfer cap (dim-while-flashing, REQ §10.4) exactly the way the
 * render loop applies them. Caps outside [0.0, 1.0] are clamped — a rogue
 * cap can dim, never brighten. Pure function, host-tested.
 */
uint8_t fx_effective_brightness(uint8_t brightness,
                                float thermal_cap,
                                float transfer_cap);

/** Fast 8-bit pseudo-random number generator (not crypto-safe). */
uint8_t fx_random8(void);

/** Seed the PRNG (called once at engine init). */
void fx_random_seed(uint32_t seed);



/* =========================================================================
 * Effect Render Functions (defined in effects_impl.c)
 * ========================================================================= */

void fx_solid       (rgbw_color_t *px, uint16_t n, const effects_state_t *st, uint32_t f, uint8_t *w, uint16_t ws);
void fx_breathing   (rgbw_color_t *px, uint16_t n, const effects_state_t *st, uint32_t f, uint8_t *w, uint16_t ws);
void fx_color_cycle (rgbw_color_t *px, uint16_t n, const effects_state_t *st, uint32_t f, uint8_t *w, uint16_t ws);
void fx_sparkle     (rgbw_color_t *px, uint16_t n, const effects_state_t *st, uint32_t f, uint8_t *w, uint16_t ws);
void fx_candle      (rgbw_color_t *px, uint16_t n, const effects_state_t *st, uint32_t f, uint8_t *w, uint16_t ws);
void fx_candle_wind (rgbw_color_t *px, uint16_t n, const effects_state_t *st, uint32_t f, uint8_t *w, uint16_t ws); /* tuner only */
void fx_candle_ember(rgbw_color_t *px, uint16_t n, const effects_state_t *st, uint32_t f, uint8_t *w, uint16_t ws); /* tuner only */
void fx_alert       (rgbw_color_t *px, uint16_t n, const effects_state_t *st, uint32_t f, uint8_t *w, uint16_t ws);
void fx_raw         (rgbw_color_t *px, uint16_t n, const effects_state_t *st, uint32_t f, uint8_t *w, uint16_t ws);
