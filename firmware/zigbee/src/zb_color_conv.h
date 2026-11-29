// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee ZCL Color Space Conversion Helpers
 *
 * Extracted from zigbee/src/main.c (ZB-13, ZB-23) so the RGB → ZCL Hue/Sat
 * and RGB → CIE 1931 XY conversions and the Scene 3 / Scene 5 representative
 * display colours can be unit-tested on the host.
 */

#pragma once

#include <stdint.h>
#include "rgbw_types.h"
#include "effects_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Convert 8-bit linear RGB to ZCL 8-bit Hue (0..254) and Saturation (0..254).
 */
void rgb_to_hs(uint8_t r, uint8_t g, uint8_t b, uint8_t *out_hue, uint8_t *out_sat);

/**
 * Convert 8-bit linear RGB to ZCL 16-bit CIE 1931 xy coordinates (0..65535)
 * using the standard D65 sRGB matrix. Falls back to D65 white point
 * (0.3127, 0.3290) when all RGB channels are zero.
 */
void rgb_to_xy(uint8_t r, uint8_t g, uint8_t b, uint16_t *out_x, uint16_t *out_y);

/**
 * Return the effective RGBW display colour used to synchronize ZCL Color
 * Control attributes for a scene/effect.
 *
 * Scene 3 (EFFECT_COLOR_CYCLE / Rainbow) and Scene 5 (EFFECT_CANDLE) have
 * color1 = {0,0,0,0} in their procedural renderers; returning a representative
 * display colour ensures recalling Scene 3 or Scene 5 updates ZCL ColorMode,
 * CurrentHue/CurrentSaturation, and CurrentX/CurrentY rather than leaving
 * stale attributes from the previous colour command (ZB-13).
 */
rgbw_color_t zb_scene_representative_color(effect_id_t effect, rgbw_color_t color1);

#ifdef __cplusplus
}
#endif
