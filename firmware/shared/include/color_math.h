// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Color Math Library
 *
 * Centralized color conversion functions for the SK6812 RGBW LED strip.
 * Used by all firmwares (Zigbee, ESPHome, Custom Wi-Fi) to ensure identical
 * color output across the ecosystem.
 *
 * IMPORTANT — LINEAR OUTPUT CONTRACT:
 *   All functions in this module output LINEAR RGBW values (0–255).
 *   Gamma correction is NOT applied here. Each firmware's render pipeline
 *   must apply gamma exactly once:
 *     - Zigbee / Custom Wi-Fi: effects_engine.c render loop → s_gamma8[] LUT
 *     - ESPHome: light entity → gamma_correct: 2.2
 *
 * Hardware reference:
 *   The SK6812 RGBW warm white die is rated 2800–3200K by the manufacturer.
 *   The firmware uses the nominal average of 3000K (333 mireds) as the
 *   physical warm limit. No per-batch calibration is performed.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "rgbw_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Constants — Color Temperature Physical Limits
 * ========================================================================= */

#define CT_MIRED_MIN  153   /**< 6500K — coolest (RGB-mixed cool white)     */
#define CT_MIRED_MAX  333   /**< 3000K — warmest (100% WW die, 0% RGB)     */

/* =========================================================================
 * Conversion Functions
 *
 * All functions output LINEAR rgbw_color_t values.
 * Gamma correction must be applied downstream, not here.
 * ========================================================================= */

/**
 * Convert mired color temperature to RGBW.
 *
 * Hardware-aware crossfade for SK6812 RGBW with a dedicated ~3000K WW die.
 * Directly blends between the WW die and RGB-mixed cool white rather than
 * computing theoretical blackbody RGB.
 *
 * Blue boost compensation is applied in the mid-range to counteract the
 * WW die's warm pull, producing more neutral whites around 4000K.
 *
 * Out-of-range inputs are clamped to [CT_MIRED_MIN, CT_MIRED_MAX].
 *
 * @param mired  Color temperature in mireds (153–333)
 * @return       Linear RGBW color
 */
rgbw_color_t color_math_mired_to_rgbw(uint16_t mired);

/**
 * Estimate mired color temperature from an RGBW color.
 *
 * Inverse of color_math_mired_to_rgbw(). Uses the W channel to
 * recover the original mired value. Exact for colors produced by
 * mired_to_rgbw(); returns the nearest valid temperature for
 * arbitrary RGBW inputs.
 *
 * @param color  Pointer to an RGBW color
 * @return       Estimated color temperature in mireds (153–333)
 */
uint16_t color_math_rgbw_to_mired(const rgbw_color_t *color);

/**
 * Convert ZCL Hue/Saturation to RGBW.
 *
 * Maps ZCL-range hue (0–254 → 0–360°) and saturation (0–254 → 0–100%)
 * to an RGB color with W=0. This is a Color Mode function — the white
 * channel is always zero.
 *
 * Value is fixed at 1.0 (full); brightness is controlled externally
 * via the Level cluster or effects engine brightness.
 *
 * @param zcl_hue  ZCL hue (0–254)
 * @param zcl_sat  ZCL saturation (0–254)
 * @return         Linear RGBW color (W is always 0)
 */
rgbw_color_t color_math_hsv_to_rgbw(uint8_t zcl_hue, uint8_t zcl_sat);

/**
 * Convert CIE 1931 xy chromaticity to RGBW.
 *
 * Color Mode only — the W channel is ALWAYS zero. This is intentional:
 * CIE XY is used exclusively for saturated color selection, where the
 * warm white die must not contribute (§3.2.1 Point 1).
 *
 * Uses a wide-gamut RGB matrix with D65 reference white.
 *
 * @param x           CIE x chromaticity (0.0–1.0)
 * @param y           CIE y chromaticity (0.0–1.0)
 * @param brightness  Luminance factor (0.0–1.0)
 * @return            Linear RGBW color (W is always 0)
 */
rgbw_color_t color_math_cie_to_rgbw(float x, float y, float brightness);

/* =========================================================================
 * UI Mode Inference
 * ========================================================================= */

/**
 * Decide whether a state should be presented as White mode or Color mode.
 *
 * §3.2.1 Point 1 requires the user interfaces to keep Color and White
 * strictly separated. This is the inverse of that mapping: given a rendered
 * RGBW value and whatever mireds the state carries, report which of the two
 * modes the UI should show.
 *
 * A state is White when either:
 *   - it carries a stored mireds value (white was chosen via the temperature
 *     slider), or
 *   - it is white-only output: W > 0 with R = G = B = 0. Two paths reach this
 *     with mireds == 0 — the factory presets, whose designated initializers
 *     omit .mireds (see factory_presets[] in preset_manager.c), and a raw
 *     4-channel `color` POST, which clears mireds explicitly. Reporting either
 *     as Color makes the UI draw a black swatch while the lamp emits white.
 *     (State restored from NVS is not such a path: effects_state_t is
 *     persisted as a whole blob, so mireds survives a reboot.)
 *
 * Anything with a lit RGB channel is Color — including RGB+W mixtures such as
 * the Candle effect, which §3.2.1 Point 3 explicitly permits the effects
 * engine to produce.
 *
 * This is a presentation hint only. It never gates the raw 4-channel API,
 * which stays independent per §3.2.1 Point 3.
 *
 * @param color   Pointer to the current RGBW color
 * @param mireds  Stored color temperature, or 0 if none
 * @return        true if the UI should show White mode, false for Color mode
 */
bool color_math_is_white_mode(const rgbw_color_t *color, uint16_t mireds);

#ifdef __cplusplus
}
#endif
