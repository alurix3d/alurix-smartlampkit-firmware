// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Effect Implementations
 *
 * All individual effect render functions, palette data, and colour
 * utility helpers.  Each effect is a stateless-per-call function that
 * writes into a pixel buffer.  Effects that need persistent state
 * across frames (fire heat, sparkle fade) use the work buffer.
 */

#include <stdlib.h>
#include <string.h>
#include "effects_internal.h"

/* =========================================================================
 * PRNG
 * ========================================================================= */

static uint32_t s_rng_state = 12345;

void fx_random_seed(uint32_t seed)
{
    s_rng_state = seed ? seed : 1;
}

uint8_t fx_random8(void)
{
    s_rng_state ^= s_rng_state << 13;
    s_rng_state ^= s_rng_state >> 17;
    s_rng_state ^= s_rng_state << 5;
    return (uint8_t)(s_rng_state & 0xFF);
}

/* =========================================================================
 * Sine Table (256 entries, 0–255 output, 128 = zero crossing)
 * ========================================================================= */

static const uint8_t s_sine_lut[256] = {
    128,131,134,137,140,143,146,149,152,155,158,161,164,167,170,173,
    176,179,182,184,187,190,193,195,198,200,203,205,208,210,213,215,
    217,219,221,224,226,228,229,231,233,235,236,238,239,241,242,244,
    245,246,247,248,249,250,251,251,252,253,253,254,254,254,255,255,
    255,255,255,254,254,254,253,253,252,251,251,250,249,248,247,246,
    245,244,242,241,239,238,236,235,233,231,229,228,226,224,221,219,
    217,215,213,210,208,205,203,200,198,195,193,190,187,184,182,179,
    176,173,170,167,164,161,158,155,152,149,146,143,140,137,134,131,
    128,125,122,119,116,113,110,107,104,101, 98, 95, 92, 89, 86, 83,
     80, 77, 74, 72, 69, 66, 63, 61, 58, 56, 53, 51, 48, 46, 43, 41,
     39, 37, 35, 32, 30, 28, 27, 25, 23, 21, 20, 18, 17, 15, 14, 12,
     11, 10,  9,  8,  7,  6,  5,  5,  4,  3,  3,  2,  2,  2,  1,  1,
      1,  1,  1,  2,  2,  2,  3,  3,  4,  5,  5,  6,  7,  8,  9, 10,
     11, 12, 14, 15, 17, 18, 20, 21, 23, 25, 27, 28, 30, 32, 35, 37,
     39, 41, 43, 46, 48, 51, 53, 56, 58, 61, 63, 66, 69, 72, 74, 77,
     80, 83, 86, 89, 92, 95, 98,101,104,107,110,113,116,119,122,125
};

uint8_t fx_sin8(uint8_t theta)
{
    return s_sine_lut[theta];
}

/* =========================================================================
 * Colour Utilities
 * ========================================================================= */


rgbw_color_t fx_hsv_to_rgbw(uint8_t h, uint8_t s, uint8_t v)

{
    rgbw_color_t c = {0, 0, 0, 0};
    if (s == 0) {
        c.r = c.g = c.b = v;
        return c;
    }

    uint8_t region    = h / 43;
    uint8_t remainder = (h - (region * 43)) * 6;
    uint8_t p = (v * (255 - s)) >> 8;
    uint8_t q = (v * (255 - ((s * remainder) >> 8))) >> 8;
    uint8_t t = (v * (255 - ((s * (255 - remainder)) >> 8))) >> 8;

    switch (region) {
        case 0:  c.r = v; c.g = t; c.b = p; break;
        case 1:  c.r = q; c.g = v; c.b = p; break;
        case 2:  c.r = p; c.g = v; c.b = t; break;
        case 3:  c.r = p; c.g = q; c.b = v; break;
        case 4:  c.r = t; c.g = p; c.b = v; break;
        default: c.r = v; c.g = p; c.b = q; break;
    }
    return c;
}




/* =========================================================================
 * Effect: Solid
 * ========================================================================= */

void fx_solid(rgbw_color_t *px, uint16_t n, const effects_state_t *st,
              uint32_t f, uint8_t *w, uint16_t ws)
{
    (void)f; (void)w; (void)ws;
    for (uint16_t i = 0; i < n; i++) {
        px[i] = st->color1;
    }
}

/* =========================================================================
 * Effect: Breathing — sine-wave brightness modulation
 * ========================================================================= */

void fx_breathing(rgbw_color_t *px, uint16_t n, const effects_state_t *st,
                  uint32_t f, uint8_t *w, uint16_t ws)
{
    (void)w; (void)ws;

    /* Phase advances faster with higher speed */
    uint8_t phase = (uint8_t)(f * (st->speed + 1) / 32);
    uint8_t sin_val = fx_sin8(phase);

    /*
     * Intensity controls the minimum brightness in the cycle.
     * High intensity (255) = full range (0 to max).
     * Low intensity  (0)   = almost no dimming.
     */
    uint8_t range = st->intensity;
    uint8_t bright = 255 - fx_scale8(255 - sin_val, range);

    for (uint16_t i = 0; i < n; i++) {
        px[i].r = fx_scale8(st->color1.r, bright);
        px[i].g = fx_scale8(st->color1.g, bright);
        px[i].b = fx_scale8(st->color1.b, bright);
        px[i].w = fx_scale8(st->color1.w, bright);
    }
}

/* =========================================================================
 * Effect: Color Cycle — rainbow / hue rotation across the ring
 * ========================================================================= */

void fx_color_cycle(rgbw_color_t *px, uint16_t n, const effects_state_t *st,
                    uint32_t f, uint8_t *w, uint16_t ws)
{
    (void)w; (void)ws;

    /* Spread determines how many hue cycles fit across the ring */
    uint8_t spread = st->intensity > 0 ? st->intensity : 1;

    for (uint16_t i = 0; i < n; i++) {
        uint8_t hue = (uint8_t)(f * (st->speed + 1) / 32
                                + (uint16_t)i * spread / n);
        px[i] = fx_hsv_to_rgbw(hue, 255, 255);
    }
}

/* =========================================================================
 * Effect: Sparkle — random LED twinkle
 * ========================================================================= */

void fx_sparkle(rgbw_color_t *px, uint16_t n, const effects_state_t *st,
                uint32_t f, uint8_t *w, uint16_t ws)
{
    (void)f;

    /*
     * Work buffer stores per-LED brightness that fades over time.
     * Higher speed = faster fade.  Higher intensity = more sparks per frame.
     */
    uint8_t fade_rate = 2 + st->speed / 16;
    uint8_t num_sparks = 1 + st->intensity / 40;

    /* Fade existing sparks */
    for (uint16_t i = 0; i < n && i < ws; i++) {
        if (w[i] > fade_rate) {
            w[i] -= fade_rate;
        } else {
            w[i] = 0;
        }
    }

    /* Ignite new sparks */
    for (uint8_t s = 0; s < num_sparks; s++) {
        uint16_t idx = fx_random8() % n;
        w[idx] = 255;
    }

    /* Render */
    for (uint16_t i = 0; i < n; i++) {
        uint8_t bright = (i < ws) ? w[i] : 0;
        px[i].r = fx_scale8(st->color1.r, bright);
        px[i].g = fx_scale8(st->color1.g, bright);
        px[i].b = fx_scale8(st->color1.b, bright);
        px[i].w = fx_scale8(st->color1.w, bright);
    }
}

/* =========================================================================
 * Effect: Candle — Warm Glow
 *
 * Smooth target-seeking brightness with warm R+W colour blending and
 * occasional deep flickers (flutter).
 *
 * Work buffer layout (per LED, 3 bytes):
 *   [0] current brightness
 *   [1] target brightness
 *   [2] dip cooldown
 * ========================================================================= */

void fx_candle(rgbw_color_t *px, uint16_t n, const effects_state_t *st,
               uint32_t f, uint8_t *w, uint16_t ws)
{
    (void)f;
    if (ws < n * 3) return;

    /* Controls */
    uint8_t lerp_speed = 2 + st->speed / 32;       /* How fast we seek the target */
    uint8_t floor_bri  = 100 + (255 - st->intensity) / 2;  /* Min brightness */
    uint8_t dip_chance = 3 + (255 - st->speed) / 32; /* Lower speed = more frequent dips */

    for (uint16_t i = 0; i < n; i++) {
        uint8_t *cur = &w[i * 3 + 0];
        uint8_t *tgt = &w[i * 3 + 1];
        uint8_t *dip = &w[i * 3 + 2];

        /* First frame init */
        if (*cur == 0 && *tgt == 0) {
            *cur = 200 + fx_random8() % 55;
            *tgt = *cur;
        }

        /* Pick new target when we've reached the current one */
        if (abs((int)*cur - (int)*tgt) < 3) {
            /* Occasional deep dip (flutter) */
            if (*dip == 0 && fx_random8() < dip_chance) {
                *tgt = floor_bri / 2 + fx_random8() % (floor_bri / 2);
                *dip = 8 + fx_random8() % 16;  /* cooldown before next dip */
            } else {
                *tgt = floor_bri + fx_random8() % (255 - floor_bri);
            }
        }

        /* Smooth lerp toward target */
        if (*cur < *tgt) {
            uint8_t step = lerp_speed + fx_random8() % 3;
            *cur = ((int)*cur + step > *tgt) ? *tgt : *cur + step;
        } else if (*cur > *tgt) {
            uint8_t step = lerp_speed + fx_random8() % 3;
            *cur = ((int)*cur - step < *tgt) ? *tgt : *cur - step;
        }

        if (*dip > 0) (*dip)--;

        /* Warm colour: dominant W with subtle amber RGB tint */
        uint8_t bri = *cur;
        px[i].w = bri;
        px[i].r = fx_scale8(bri, 40);   /* subtle amber */
        px[i].g = fx_scale8(bri, 8);    /* hint of warmth */
        px[i].b = 0;
    }
}

/* =========================================================================
 * Effect: Alert — pulsing flash for notifications
 * ========================================================================= */

void fx_alert(rgbw_color_t *px, uint16_t n, const effects_state_t *st,
              uint32_t f, uint8_t *w, uint16_t ws)
{
    (void)w; (void)ws;

    /*
     * Sharp on/off pulsing.  Speed controls the frequency.
     * Intensity controls the duty cycle (how much of each period is "on").
     */
    uint16_t period = 60 - (uint16_t)st->speed * 55 / 255;  /* ~60 to ~5 frames */
    if (period < 2) period = 2;
    uint16_t duty = (uint16_t)st->intensity * period / 255;
    if (duty < 1) duty = 1;

    bool on = ((f % period) < duty);

    for (uint16_t i = 0; i < n; i++) {
        px[i] = on ? st->color1 : COLOR_BLACK;
    }
}

/* =========================================================================
 * Effect: Candle — Wind  (dev tuner only; not in production dispatch table)
 *
 * Simulates wind gusts blowing across the flame. A "gust" is a
 * travelling wave of reduced brightness that propagates across the
 * LED ring. Between gusts, LEDs flicker independently.
 *
 * Work buffer layout (per LED, 2 bytes):
 *   [0] current brightness
 *   [1] gust influence (0 = none, >0 = being blown)
 * Plus 2 bytes at the end for gust state:
 *   [n*2 + 0] gust position
 *   [n*2 + 1] gust intensity
 * ========================================================================= */

void fx_candle_wind(rgbw_color_t *px, uint16_t n, const effects_state_t *st,
                    uint32_t f, uint8_t *w, uint16_t ws)
{
    if (ws < (uint16_t)(n * 2 + 2)) return;

    uint8_t *gust_pos = &w[n * 2];
    uint8_t *gust_str = &w[n * 2 + 1];
    uint8_t flicker_range = 30 + st->intensity / 4;
    uint8_t base_bri = 180 + (255 - st->intensity) / 4;

    /* Gust logic: periodically start a new gust */
    uint8_t gust_freq = 8 + (255 - st->speed) / 8;
    if (*gust_str == 0 && (f % gust_freq) == 0 && fx_random8() < 80) {
        *gust_pos = 0;
        *gust_str = 80 + fx_random8() % 120;
    }

    /* Advance gust across the ring */
    uint8_t gust_width = 2 + n / 4;
    if (*gust_str > 0) {
        for (uint16_t i = 0; i < n; i++) {
            int dist = abs((int)i - (int)*gust_pos);
            if (dist < gust_width) {
                uint8_t influence = (uint8_t)((uint16_t)*gust_str * (gust_width - dist) / gust_width);
                w[i * 2 + 1] = influence;
            }
        }
        uint8_t gust_speed = 1 + st->speed / 64;
        if ((f % (4 - (gust_speed > 3 ? 3 : gust_speed))) == 0) {
            (*gust_pos)++;
            if (*gust_pos >= n + gust_width) {
                *gust_str = 0;
            }
            if (*gust_str > 3) *gust_str -= 3;
        }
    } else {
        for (uint16_t i = 0; i < n; i++) w[i * 2 + 1] = 0;
    }

    for (uint16_t i = 0; i < n; i++) {
        uint8_t *cur = &w[i * 2];
        uint8_t gust_inf = w[i * 2 + 1];

        if (*cur == 0) *cur = base_bri;
        int16_t val = (int16_t)*cur;
        int8_t delta = (int8_t)(fx_random8() % 9) - 4;
        val += delta;

        int16_t effective_bri = val - gust_inf;
        if (effective_bri < 40) effective_bri = 40;
        if (effective_bri > 255) effective_bri = 255;
        *cur = (uint8_t)(val < 60 ? 60 : (val > 255 ? 255 : val));

        uint8_t bri = (uint8_t)effective_bri;
        uint8_t gust_color_shift = gust_inf / 3;
        px[i].w = bri > gust_color_shift ? bri - gust_color_shift : 0;
        px[i].r = fx_scale8(bri, 50 + gust_color_shift);
        px[i].g = fx_scale8(bri, 10);
        px[i].b = 0;

        (void)flicker_range; /* suppress unused warning */
    }
}

/* =========================================================================
 * Effect: Candle — Ember  (dev tuner only; not in production dispatch table)
 *
 * Deep red-orange slow pulsing glow, like embers in a dying fire.
 * Each LED has its own slow sine-like oscillation with staggered
 * phases, creating a gentle "breathing" of warm coals.
 *
 * Work buffer layout (per LED, 2 bytes):
 *   [0] phase accumulator (0-255)
 *   [1] phase speed (randomised per LED)
 * ========================================================================= */

void fx_candle_ember(rgbw_color_t *px, uint16_t n, const effects_state_t *st,
                     uint32_t f, uint8_t *w, uint16_t ws)
{
    (void)f;
    if (ws < n * 2) return;

    uint8_t speed_base = 1 + st->speed / 64;
    uint8_t bright_range = 60 + st->intensity / 2;
    uint8_t min_bri = 40 + (255 - st->intensity) / 3;

    for (uint16_t i = 0; i < n; i++) {
        uint8_t *phase = &w[i * 2 + 0];
        uint8_t *spd   = &w[i * 2 + 1];

        if (*spd == 0) {
            *phase = (uint8_t)(i * 37 + fx_random8());
            *spd = speed_base + fx_random8() % (speed_base + 2);
        }

        *phase += *spd;
        uint8_t tri = (*phase < 128) ? *phase * 2 : (255 - *phase) * 2;
        uint8_t bri = min_bri + fx_scale8(tri, bright_range);

        if (fx_random8() < 3) {
            bri = (bri + 40 > 255) ? 255 : bri + 40;
        }

        px[i].r = bri;
        px[i].g = fx_scale8(bri, 35);
        px[i].b = 0;
        px[i].w = fx_scale8(bri, 15);
    }
}

/* =========================================================================
 * Effective brightness under multiplicative caps (BUG-18 / BUG-11)
 * ========================================================================= */

uint8_t fx_effective_brightness(uint8_t brightness,
                                float thermal_cap,
                                float transfer_cap)
{
    /* Clamp: a cap can only dim, never brighten. The negated >= form makes
     * NaN land in the first branch (comparisons with NaN are false), so a
     * NaN cap fails dark rather than un-dimming a capped lamp. */
    if (!(thermal_cap >= 0.0f)) thermal_cap = 0.0f;
    if (thermal_cap > 1.0f) thermal_cap = 1.0f;
    if (!(transfer_cap >= 0.0f)) transfer_cap = 0.0f;
    if (transfer_cap > 1.0f) transfer_cap = 1.0f;

    return (uint8_t)((float)brightness * thermal_cap * transfer_cap);
}
