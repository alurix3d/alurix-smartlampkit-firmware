// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — RGBW Color Types
 *
 * Basic RGBW color type and predefined constants.
 * Shared across all firmware images (setup portal, custom-wifi, zigbee).
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t w;
} rgbw_color_t;

/* Predefined colors */
#define COLOR_BLACK      ((rgbw_color_t){  0,   0,   0,   0})
#define COLOR_WHITE_WW   ((rgbw_color_t){  0,   0,   0, 255})
#define COLOR_RED        ((rgbw_color_t){255,   0,   0,   0})
#define COLOR_GREEN      ((rgbw_color_t){  0, 255,   0,   0})
#define COLOR_BLUE       ((rgbw_color_t){  0,   0, 255,   0})
#define COLOR_ORANGE     ((rgbw_color_t){255, 165,   0,   0})
#define COLOR_YELLOW     ((rgbw_color_t){255, 255,   0,   0})
#define COLOR_CYAN       ((rgbw_color_t){  0, 255, 255,   0})
#define COLOR_MAGENTA    ((rgbw_color_t){255,   0, 255,   0})

#ifdef __cplusplus
}
#endif
