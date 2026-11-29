// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Color Math Library (Implementation)
 *
 * Extracted from firmware/zigbee/src/main.c to provide identical color
 * conversion across all firmwares. See color_math.h for the output contract.
 */

#include "color_math.h"
#include <math.h>

/* =========================================================================
 * mired_to_rgbw — Color Temperature crossfade
 * ========================================================================= */

rgbw_color_t color_math_mired_to_rgbw(uint16_t mired)
{
    /* Clamp to our physically reproducible range */
    if (mired < CT_MIRED_MIN) mired = CT_MIRED_MIN;
    if (mired > CT_MIRED_MAX) mired = CT_MIRED_MAX;

    /* 0.0 = coolest (6500K), 1.0 = warmest (3000K, native WW die) */
    float warm_frac = (float)(mired - CT_MIRED_MIN) / (float)(CT_MIRED_MAX - CT_MIRED_MIN);

    /* --- Warm channel: dedicated WW die (~3000K) --- */
    uint8_t w = (uint8_t)(warm_frac * 255.0f);

    /* --- Cool channel: RGB-mixed white --- */
    float cool_frac = 1.0f - warm_frac;

    /* At pure cool (6500K), use full RGB white.
     * Add a slight blue bias in the mid-range to counteract the WW die's
     * warm pull, producing a more neutral result around 4000K. */
    float blue_boost = 1.0f + 0.15f * warm_frac * (1.0f - warm_frac) * 4.0f;
    /* Peak boost of ~15% at the midpoint (warm_frac=0.5), tapering to 0 at extremes */

    uint8_t r = (uint8_t)(cool_frac * 255.0f);
    uint8_t g = (uint8_t)(cool_frac * 255.0f);
    float b_val = cool_frac * 255.0f * blue_boost;
    uint8_t b = (uint8_t)(b_val > 255.0f ? 255.0f : b_val);

    rgbw_color_t color = { .r = r, .g = g, .b = b, .w = w };
    return color;
}

/* =========================================================================
 * rgbw_to_mired — Estimate color temperature from RGBW
 *
 * Inverse of mired_to_rgbw.  Uses the W channel as the primary signal
 * since the forward mapping is a linear W crossfade:
 *   warm_frac = (mired - CT_MIRED_MIN) / (CT_MIRED_MAX - CT_MIRED_MIN)
 *   W = warm_frac * 255
 * Therefore:
 *   mired ≈ W * (CT_MIRED_MAX - CT_MIRED_MIN) / 255 + CT_MIRED_MIN
 *
 * This estimate is exact for colors produced by mired_to_rgbw().
 * For arbitrary RGBW values it returns the nearest temperature in
 * the [CT_MIRED_MIN, CT_MIRED_MAX] range.
 * ========================================================================= */

uint16_t color_math_rgbw_to_mired(const rgbw_color_t *color)
{
    uint16_t range = CT_MIRED_MAX - CT_MIRED_MIN;
    uint16_t mired = (uint16_t)((uint32_t)color->w * range / 255) + CT_MIRED_MIN;
    if (mired < CT_MIRED_MIN) mired = CT_MIRED_MIN;
    if (mired > CT_MIRED_MAX) mired = CT_MIRED_MAX;
    return mired;
}

/* =========================================================================
 * is_white_mode — Which UI mode should represent this state?
 *
 * See the header for the rule. Kept here beside rgbw_to_mired because the
 * two are used together: a caller that gets `true` from this function then
 * needs a mireds value to show, and for a white-only state carrying no
 * stored mireds that value comes from rgbw_to_mired().
 * ========================================================================= */

bool color_math_is_white_mode(const rgbw_color_t *color, uint16_t mireds)
{
    if (mireds > 0) {
        return true;
    }
    return color->w > 0 && color->r == 0 && color->g == 0 && color->b == 0;
}

/* =========================================================================
 * hsv_to_rgbw — ZCL Hue/Saturation to RGBW (Color Mode, W=0)
 * ========================================================================= */

rgbw_color_t color_math_hsv_to_rgbw(uint8_t zcl_hue, uint8_t zcl_sat)
{
    /* Map ZCL ranges to standard HSV */
    float h = ((float)zcl_hue / 254.0f) * 360.0f;
    float s = (float)zcl_sat / 254.0f;
    float v = 1.0f; /* Full value — brightness is controlled by Level cluster */

    float c = v * s;
    float x_val = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f));
    float m = v - c;

    float r = 0, g = 0, b = 0;
    if (h < 60)       { r = c; g = x_val; b = 0; }
    else if (h < 120) { r = x_val; g = c; b = 0; }
    else if (h < 180) { r = 0; g = c; b = x_val; }
    else if (h < 240) { r = 0; g = x_val; b = c; }
    else if (h < 300) { r = x_val; g = 0; b = c; }
    else              { r = c; g = 0; b = x_val; }

    rgbw_color_t color;
    color.r = (uint8_t)((r + m) * 255.0f);
    color.g = (uint8_t)((g + m) * 255.0f);
    color.b = (uint8_t)((b + m) * 255.0f);
    color.w = 0;
    return color;
}

/* =========================================================================
 * cie_to_rgbw — CIE 1931 xy to RGBW (Color Mode, W=0 always)
 * ========================================================================= */

rgbw_color_t color_math_cie_to_rgbw(float x, float y, float brightness)
{
    float z = 1.0f - x - y;
    float Y = brightness;
    if (y < 0.001f) y = 0.001f;
    float X = (Y / y) * x;
    float Z = (Y / y) * z;

    /* Wide-gamut RGB matrix (D65 reference) */
    float r = X *  1.656492f - Y * 0.354851f - Z * 0.255038f;
    float g = -X * 0.707196f + Y * 1.655397f + Z * 0.036152f;
    float b = X *  0.051713f - Y * 0.121364f + Z * 1.011530f;

    /* No sRGB gamma transfer — output linear values.
     * The effects engine applies gamma 2.2 via s_gamma8[] LUT. */
    r = r < 0 ? 0 : (r > 1 ? 1 : r);
    g = g < 0 ? 0 : (g > 1 ? 1 : g);
    b = b < 0 ? 0 : (b > 1 ? 1 : b);

    rgbw_color_t color;
    color.r = (uint8_t)(r * 255.0f);
    color.g = (uint8_t)(g * 255.0f);
    color.b = (uint8_t)(b * 255.0f);
    color.w = 0;  /* CIE XY is Color Mode only — W is always zero */
    return color;
}
