// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee ZCL Color Space Conversion Helpers
 *
 * Extracted from zigbee/src/main.c (ZB-13, ZB-23).
 */

#include "zb_color_conv.h"
#include <stddef.h>

void rgb_to_hs(uint8_t r, uint8_t g, uint8_t b, uint8_t *out_hue, uint8_t *out_sat)
{
    uint8_t max_c = r > g ? (r > b ? r : b) : (g > b ? g : b);
    uint8_t min_c = r < g ? (r < b ? r : b) : (g < b ? g : b);
    uint8_t delta = max_c - min_c;
    uint8_t zcl_hue = 0;
    uint8_t zcl_sat = 0;

    if (delta > 0 && max_c > 0) {
        int hue_deg;
        if (max_c == r) {
            hue_deg = 60 * ((int)g - (int)b) / (int)delta;
        } else if (max_c == g) {
            hue_deg = 60 * ((int)b - (int)r) / (int)delta + 120;
        } else {
            hue_deg = 60 * ((int)r - (int)g) / (int)delta + 240;
        }
        if (hue_deg < 0) {
            hue_deg += 360;
        }
        zcl_hue = (uint8_t)((uint32_t)hue_deg * 254U / 360U);
        zcl_sat = (uint8_t)((uint32_t)delta * 254U / (uint32_t)max_c);
    }

    if (out_hue) {
        *out_hue = zcl_hue;
    }
    if (out_sat) {
        *out_sat = zcl_sat;
    }
}

void rgb_to_xy(uint8_t r, uint8_t g, uint8_t b, uint16_t *out_x, uint16_t *out_y)
{
    float r_f = (float)r / 255.0f;
    float g_f = (float)g / 255.0f;
    float b_f = (float)b / 255.0f;

    /* Standard D65 sRGB matrix */
    float X = 0.4124f * r_f + 0.3576f * g_f + 0.1805f * b_f;
    float Y = 0.2126f * r_f + 0.7152f * g_f + 0.0722f * b_f;
    float Z = 0.0193f * r_f + 0.1192f * g_f + 0.9505f * b_f;

    float sum = X + Y + Z;
    uint16_t zcl_x;
    uint16_t zcl_y;
    if (sum > 0.0001f) {
        float fx = (X / sum) * 65536.0f;
        float fy = (Y / sum) * 65536.0f;
        if (fx < 0.0f) fx = 0.0f;
        if (fx > 65535.0f) fx = 65535.0f;
        if (fy < 0.0f) fy = 0.0f;
        if (fy > 65535.0f) fy = 65535.0f;
        zcl_x = (uint16_t)fx;
        zcl_y = (uint16_t)fy;
    } else {
        zcl_x = (uint16_t)(0.3127f * 65536.0f);
        zcl_y = (uint16_t)(0.3290f * 65536.0f);
    }

    if (out_x) {
        *out_x = zcl_x;
    }
    if (out_y) {
        *out_y = zcl_y;
    }
}

rgbw_color_t zb_scene_representative_color(effect_id_t effect, rgbw_color_t color1)
{
    if (color1.r == 0 && color1.g == 0 && color1.b == 0 && color1.w == 0) {
        if (effect == EFFECT_COLOR_CYCLE) {
            /* Scene 3 (Color Cycle / Rainbow): vivid magenta/rainbow representative colour */
            rgbw_color_t rainbow_rep = { .r = 255, .g = 0, .b = 128, .w = 0 };
            return rainbow_rep;
        }
        if (effect == EFFECT_CANDLE) {
            /* Scene 5 (Candle): warm orange ember glow */
            rgbw_color_t candle_rep = { .r = 255, .g = 80, .b = 0, .w = 0 };
            return candle_rep;
        }
    }
    return color1;
}
