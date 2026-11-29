// SPDX-License-Identifier: GPL-3.0-only
/**
 * Compiles the REAL firmware/shared/src/effects_engine.c into the including
 * translation unit, for host suites that test the shipped tables and render
 * path rather than copies of them (SH-21).
 *
 * Include it once, from a .c file, after any #define the suite needs the
 * engine to see. The mock freertos/FreeRTOS.h and freertos/task.h are
 * deliberately empty, so the task surface the engine uses is defined here:
 * the render task is never started (xTaskCreate reports success and does
 * nothing), and a suite steps render_frame() itself. The engine's thermal and
 * notification collaborators are neutral: no thermal cap, no overlay.
 *
 * test_effects_publish.c has its own shims (a moving tick count and a
 * notification hook it uses as a mid-render seam), so it does not use this.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>   /* calloc/free: on the device FreeRTOS.h brings these in */

typedef void *TaskHandle_t;
typedef int   BaseType_t;
#define pdPASS 1
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) (ms)

static BaseType_t xTaskCreate(void *fn, const char *name, int stack,
                              void *param, int prio, TaskHandle_t *handle)
{
    (void)fn; (void)name; (void)stack; (void)param; (void)prio; (void)handle;
    return pdPASS;
}
static void vTaskDelay(uint32_t ticks) { (void)ticks; }
static void vTaskDelete(TaskHandle_t handle) { (void)handle; }
static uint32_t xTaskGetTickCount(void) { return 0; }

#include "rgbw_types.h"
float thermal_manager_get_cap(void);
bool notification_manager_render(rgbw_color_t *pixels, uint16_t num_leds,
                                 uint32_t frame);

#include "effects_engine.c"

float thermal_manager_get_cap(void) { return 1.0f; }
bool notification_manager_render(rgbw_color_t *pixels, uint16_t num_leds,
                                 uint32_t frame)
{
    (void)pixels; (void)num_leds; (void)frame;
    return false;
}

/* Undo effects_engine_init() so the next test initialises from scratch, as
 * the firmware does once at boot. */
static inline void effects_engine_host_reset(void)
{
    free(s_pixels);      s_pixels = NULL;
    free(s_frame);       s_frame = NULL;
    free(s_last_pixels); s_last_pixels = NULL;
    free(s_trans_from);  s_trans_from = NULL;
    free(s_raw_pixels);  s_raw_pixels = NULL;
    free(s_work);        s_work = NULL;
    s_initialised = false;
    s_task = NULL;
    s_trans_frames_total = 0;
    s_trans_frames_rem = 0;
    s_trans_level = false;
}
