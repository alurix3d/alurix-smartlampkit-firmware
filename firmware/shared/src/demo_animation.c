// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Factory Demo Animation
 *
 * Circular RGBW wipe: cycles a single bright LED around the ring
 * through Red → Green → Blue → Warm White. Validates all LEDs,
 * data line, and level shifter are working.
 */

#include "demo_animation.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdbool.h>

static const char *TAG = "demo";

/* Non-NULL from start until the task has made its last write to the strip. */
static TaskHandle_t volatile s_task = NULL;
static volatile bool s_running = false;

/* demo_animation_stop()'s wait: one frame (80 ms) plus the closing refresh is
 * the normal case; the limit only keeps a stuck task from hanging the caller. */
#define DEMO_STOP_POLL_MS    10
#define DEMO_STOP_TIMEOUT_MS 500

typedef struct {
    led_strip_handle_t strip;
    uint16_t           num_leds;
} demo_ctx_t;

static demo_ctx_t s_ctx;

/* The 4 color phases: Red, Green, Blue, Warm White */
static const uint8_t phases[][4] = {
    /* R,   G,   B,   W */
    { 255,   0,   0,   0 },   /* Red   */
    {   0, 255,   0,   0 },   /* Green */
    {   0,   0, 255,   0 },   /* Blue  */
    {   0,   0,   0, 255 },   /* White */
};
#define NUM_PHASES (sizeof(phases) / sizeof(phases[0]))

static void demo_task(void *pvParameters)
{
    demo_ctx_t *ctx = (demo_ctx_t *)pvParameters;
    ESP_LOGI(TAG, "Demo animation started on %d LEDs", ctx->num_leds);

    uint8_t phase = 0;
    uint8_t pos = 0;

    while (s_running) {
        /* Clear all LEDs */
        led_strip_clear(ctx->strip);

        /* Set the active LED to the current phase color */
        led_strip_set_pixel_rgbw(ctx->strip, pos,
            phases[phase][0], phases[phase][1],
            phases[phase][2], phases[phase][3]);

        /* Add a dimmer trailing LED for a smooth wipe look */
        uint8_t trail = (pos == 0) ? ctx->num_leds - 1 : pos - 1;
        led_strip_set_pixel_rgbw(ctx->strip, trail,
            phases[phase][0] / 4, phases[phase][1] / 4,
            phases[phase][2] / 4, phases[phase][3] / 4);

        led_strip_refresh(ctx->strip);

        pos++;
        if (pos >= ctx->num_leds) {
            pos = 0;
            phase = (phase + 1) % NUM_PHASES;
        }

        vTaskDelay(pdMS_TO_TICKS(80));  /* ~12.5 FPS wipe speed */
    }

    led_strip_clear(ctx->strip);
    led_strip_refresh(ctx->strip);
    ESP_LOGI(TAG, "Demo animation stopped");
    s_task = NULL;  /* Releases demo_animation_stop(): the strip is free now */
    vTaskDelete(NULL);
}

esp_err_t demo_animation_start(led_strip_handle_t strip, uint16_t num_leds)
{
    if (s_running) return ESP_OK;
    if (s_task != NULL) return ESP_FAIL;  /* A stopped task has not exited yet */

    s_ctx.strip    = strip;
    s_ctx.num_leds = num_leds;
    s_running = true;

    BaseType_t ret = xTaskCreate(demo_task, "demo", 2048, &s_ctx, 3,
                                 (TaskHandle_t *)&s_task);
    if (ret != pdPASS) {
        s_running = false;
        s_task = NULL;
        return ESP_FAIL;
    }
    return ESP_OK;
}

void demo_animation_stop(void)
{
    s_running = false;

    /* BUG-441: the task's closing clear must land before the caller touches
     * the strip, or it blanks the start of the celebration wipe. */
    for (uint32_t waited_ms = 0;
         s_task != NULL && waited_ms < DEMO_STOP_TIMEOUT_MS;
         waited_ms += DEMO_STOP_POLL_MS) {
        vTaskDelay(pdMS_TO_TICKS(DEMO_STOP_POLL_MS));
    }
    if (s_task != NULL) {
        ESP_LOGW(TAG, "Demo task still running after %d ms", DEMO_STOP_TIMEOUT_MS);
    }
}

/* =========================================================================
 * First-Connection Celebration Wipe
 *
 * ⚠️  SYNC WARNING — This animation must be visually identical across all
 *     three firmwares (Custom Wi-Fi, Zigbee, ESPHome).
 *     • C implementation (this file): used by Custom Wi-Fi and Zigbee.
 *     • ESPHome mirror: firmware/esphome/smart-lamp.yaml (celebration_wipe).
 *     If you change one, update the other!
 *
 * Plays synchronously (blocking) on the calling task.
 * Sequence at 50% brightness (127/255):
 *   1. Warm white wipe — LED 0..N over ~600ms
 *   2. Rainbow wipe    — LED 0..N over ~500ms (HSV hues across ring)
 *   3. Blackout        — 500ms
 *   4. Warm white flash — all on for 800ms, then off
 * Release control back to the effects engine render task when done.
 * ========================================================================= */

/* Helper: HSV (hue 0-359°, s/v 0-255) → RGBW (W=0, pure RGB colour) */
static void hsv_to_rgb(uint16_t hue, uint8_t s, uint8_t v,
                       uint8_t *r, uint8_t *g, uint8_t *b)
{
    uint8_t region  = (uint8_t)(hue / 60) % 6;
    uint8_t frac    = (uint8_t)((hue % 60) * 255 / 60);
    uint8_t p = (uint8_t)((uint16_t)v * (255 - s) / 255);
    uint8_t q = (uint8_t)((uint16_t)v * (255 - ((uint16_t)s * frac / 255)) / 255);
    uint8_t t = (uint8_t)((uint16_t)v * (255 - ((uint16_t)s * (255 - frac) / 255)) / 255);
    switch (region) {
        case 0: *r = v; *g = t; *b = p; break;
        case 1: *r = q; *g = v; *b = p; break;
        case 2: *r = p; *g = v; *b = t; break;
        case 3: *r = p; *g = q; *b = v; break;
        case 4: *r = t; *g = p; *b = v; break;
        default:*r = v; *g = p; *b = q; break;
    }
}

void demo_animation_first_connect_wipe(led_strip_handle_t strip, uint16_t num_leds)
{
    if (!strip || num_leds == 0) return;
    ESP_LOGI(TAG, "First-connect celebration wipe starting");

    const uint8_t BRI = 127;  /* 50% brightness across entire sequence */

    /* ---- Phase 1: Warm white wipe — 600ms total, 100ms pause ------------ */
    uint32_t ms_per_led_warm = 600 / num_leds;
    if (ms_per_led_warm < 10) ms_per_led_warm = 10;

    led_strip_clear(strip);
    led_strip_refresh(strip);

    for (uint16_t i = 0; i < num_leds; i++) {
        /* Warm white: slight red tint + W channel */
        led_strip_set_pixel_rgbw(strip, i, BRI / 4, 0, 0, BRI);
        led_strip_refresh(strip);
        vTaskDelay(pdMS_TO_TICKS(ms_per_led_warm));
    }
    vTaskDelay(pdMS_TO_TICKS(100));  /* pause after warm wipe */

    /* ---- Phase 2: Rainbow wipe — 500ms total, 75ms pause ---------------- */
    uint32_t ms_per_led_rain = 500 / num_leds;
    if (ms_per_led_rain < 10) ms_per_led_rain = 10;

    /* Spread hues evenly around 360° across the ring */
    for (uint16_t i = 0; i < num_leds; i++) {
        uint16_t hue = (uint16_t)(i * 360 / num_leds);
        uint8_t r, g, b;
        hsv_to_rgb(hue, 255, BRI, &r, &g, &b);
        led_strip_set_pixel_rgbw(strip, i, r, g, b, 0);
        led_strip_refresh(strip);
        vTaskDelay(pdMS_TO_TICKS(ms_per_led_rain));
    }
    vTaskDelay(pdMS_TO_TICKS(75));  /* pause after rainbow wipe */

    /* ---- Phase 3: Blackout — 500ms ------------------------------------- */
    led_strip_clear(strip);
    led_strip_refresh(strip);
    vTaskDelay(pdMS_TO_TICKS(500));

    /* ---- Phase 4: Flash — 800ms ---------------------------------------- */
    /* All LEDs on at warm white */
    for (uint16_t i = 0; i < num_leds; i++) {
        led_strip_set_pixel_rgbw(strip, i, BRI / 4, 0, 0, BRI);
    }
    led_strip_refresh(strip);
    vTaskDelay(pdMS_TO_TICKS(800));

    /* All off */
    led_strip_clear(strip);
    led_strip_refresh(strip);

    ESP_LOGI(TAG, "First-connect wipe complete — handing back to effects engine");
}
