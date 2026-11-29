// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Notification Manager Implementation (ESPHome Copy)
 *
 * Standalone implementation for ESPHome. Does NOT depend on the shared
 * effects engine component. All rendering math is self-contained.
 *
 * The canonical version lives in firmware/custom-wifi/src/notification_manager.c.
 * Changes to the core slot/priority logic must be mirrored manually.
 */

#include "notification_manager.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "notify";

/* =========================================================================
 * Inline Utilities (self-contained — mirrors shared/effects_internal.h)
 * ========================================================================= */

/** Scale a uint8_t by a uint8_t factor:  (val * (scale+1)) >> 8 */
static inline uint8_t scale8(uint8_t val, uint8_t scale)
{
    return ((uint16_t)val * ((uint16_t)scale + 1)) >> 8;
}

/** 8-bit sine approximation: returns 0–255, 128 is zero-crossing. */
static uint8_t sin8(uint8_t theta)
{
    /* Quarter-wave LUT, 64 entries, covering 0°–90°. */
    static const uint8_t lut[64] = {
        128,131,134,137,140,143,146,149,152,155,158,162,165,167,170,173,
        176,179,182,185,188,190,193,196,198,201,203,206,208,211,213,215,
        218,220,222,224,226,228,230,232,234,235,237,238,240,241,243,244,
        245,246,248,249,250,250,251,252,253,253,254,254,254,255,255,255
    };
    if (theta < 64)       return lut[theta];
    if (theta < 128)      return lut[127 - theta];
    if (theta < 192)      return 255 - lut[theta - 128];
    return 255 - lut[255 - theta];
}

/* =========================================================================
 * Module State
 * ========================================================================= */

static bool              s_initialised = false;
static SemaphoreHandle_t s_mutex       = NULL;
static notify_slot_t     s_slots[NOTIFY_MAX_SLOTS];

/* =========================================================================
 * Effect Name Tables
 * ========================================================================= */

static const char *s_fx_names[] = {
    [NOTIFY_FX_SOLID] = "solid",
    [NOTIFY_FX_PULSE] = "pulse",
    [NOTIFY_FX_FLASH] = "flash",
    [NOTIFY_FX_WIPE]  = "wipe",
};

int notification_effect_from_name(const char *name)
{
    if (!name) return -1;
    for (int i = 0; i < NOTIFY_FX_COUNT; i++) {
        if (strcmp(name, s_fx_names[i]) == 0) return i;
    }
    return -1;
}

const char *notification_effect_name(notify_effect_t fx)
{
    if (fx >= NOTIFY_FX_COUNT) return "unknown";
    return s_fx_names[fx];
}

/* =========================================================================
 * Internal Helpers
 * ========================================================================= */

static void expire_slots(void)
{
    uint32_t now = xTaskGetTickCount();
    for (int i = 0; i < NOTIFY_MAX_SLOTS; i++) {
        if (s_slots[i].active && s_slots[i].duration_ms > 0) {
            uint32_t elapsed = (now - s_slots[i].start_tick) * portTICK_PERIOD_MS;
            if (elapsed >= s_slots[i].duration_ms) {
                ESP_LOGI(TAG, "Notification expired (priority %d)", s_slots[i].priority);
                s_slots[i].active = false;
            }
        }
    }
}

static notify_slot_t *find_winning_slot(void)
{
    notify_slot_t *winner = NULL;
    for (int i = 0; i < NOTIFY_MAX_SLOTS; i++) {
        if (s_slots[i].active) {
            if (!winner || s_slots[i].priority < winner->priority) {
                winner = &s_slots[i];
            }
        }
    }
    return winner;
}

/* =========================================================================
 * Renderers (self-contained, no shared library dependency)
 * ========================================================================= */

static void render_solid(uint8_t *px, uint16_t n, notify_rgbw_t color,
                          uint8_t bri)
{
    for (uint16_t i = 0; i < n; i++) {
        px[i * 4 + 0] = scale8(color.r, bri);
        px[i * 4 + 1] = scale8(color.g, bri);
        px[i * 4 + 2] = scale8(color.b, bri);
        px[i * 4 + 3] = scale8(color.w, bri);
    }
}

static void render_pulse(uint8_t *px, uint16_t n, notify_rgbw_t color,
                          uint8_t bri, uint32_t frame)
{
    uint8_t theta = (uint8_t)(frame * 17);
    uint8_t sin_val = sin8(theta);
    uint8_t mod_bri = scale8(bri, sin_val);

    for (uint16_t i = 0; i < n; i++) {
        px[i * 4 + 0] = scale8(color.r, mod_bri);
        px[i * 4 + 1] = scale8(color.g, mod_bri);
        px[i * 4 + 2] = scale8(color.b, mod_bri);
        px[i * 4 + 3] = scale8(color.w, mod_bri);
    }
}

static void render_flash(uint8_t *px, uint16_t n, notify_rgbw_t color,
                           uint8_t bri, uint32_t frame)
{
    bool on = ((frame / 5) % 2) == 0;
    for (uint16_t i = 0; i < n; i++) {
        if (on) {
            px[i * 4 + 0] = scale8(color.r, bri);
            px[i * 4 + 1] = scale8(color.g, bri);
            px[i * 4 + 2] = scale8(color.b, bri);
            px[i * 4 + 3] = scale8(color.w, bri);
        } else {
            px[i * 4 + 0] = 0;
            px[i * 4 + 1] = 0;
            px[i * 4 + 2] = 0;
            px[i * 4 + 3] = 0;
        }
    }
}

static void render_wipe(uint8_t *px, uint16_t n, notify_rgbw_t color,
                          uint8_t bri, uint32_t frame)
{
    uint16_t frames_per_led = 3;
    uint16_t total_wipe_frames = frames_per_led * n;
    uint16_t wipe_pos = frame / frames_per_led;

    for (uint16_t i = 0; i < n; i++) {
        if (i <= wipe_pos || frame >= total_wipe_frames) {
            px[i * 4 + 0] = scale8(color.r, bri);
            px[i * 4 + 1] = scale8(color.g, bri);
            px[i * 4 + 2] = scale8(color.b, bri);
            px[i * 4 + 3] = scale8(color.w, bri);
        } else {
            px[i * 4 + 0] = 0;
            px[i * 4 + 1] = 0;
            px[i * 4 + 2] = 0;
            px[i * 4 + 3] = 0;
        }
    }
}

/* =========================================================================
 * Public API
 * ========================================================================= */

esp_err_t notification_manager_init(void)
{
    if (s_initialised) return ESP_ERR_INVALID_STATE;

    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) return ESP_ERR_NO_MEM;

    memset(s_slots, 0, sizeof(s_slots));
    s_initialised = true;
    ESP_LOGI(TAG, "Notification manager initialised (%d slots)", NOTIFY_MAX_SLOTS);
    return ESP_OK;
}

esp_err_t notification_manager_set(uint8_t priority,
                                    notify_rgbw_t color,
                                    notify_effect_t effect,
                                    uint8_t brightness,
                                    uint32_t duration_ms)
{
    if (!s_initialised) return ESP_ERR_INVALID_STATE;
    if (priority < NOTIFY_PRIORITY_MIN || priority > NOTIFY_PRIORITY_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (effect >= NOTIFY_FX_COUNT) return ESP_ERR_INVALID_ARG;
    if (duration_ms > NOTIFY_MAX_DURATION_MS) duration_ms = NOTIFY_MAX_DURATION_MS;

    xSemaphoreTake(s_mutex, portMAX_DELAY);

    int target = -1;
    for (int i = 0; i < NOTIFY_MAX_SLOTS; i++) {
        if (s_slots[i].active && s_slots[i].priority == priority) {
            target = i;
            break;
        }
    }
    if (target < 0) {
        expire_slots();
        for (int i = 0; i < NOTIFY_MAX_SLOTS; i++) {
            if (!s_slots[i].active) {
                target = i;
                break;
            }
        }
    }

    if (target < 0) {
        xSemaphoreGive(s_mutex);
        ESP_LOGW(TAG, "All %d notification slots full", NOTIFY_MAX_SLOTS);
        return ESP_ERR_NO_MEM;
    }

    s_slots[target] = (notify_slot_t){
        .active      = true,
        .priority    = priority,
        .color       = color,
        .effect      = effect,
        .brightness  = brightness,
        .duration_ms = duration_ms,
        .start_tick  = xTaskGetTickCount(),
    };

    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "Notification set: priority=%d effect=%s duration=%lums bri=%d",
             priority, notification_effect_name(effect),
             (unsigned long)duration_ms, brightness);
    return ESP_OK;
}

esp_err_t notification_manager_clear(uint8_t priority)
{
    if (!s_initialised) return ESP_ERR_INVALID_STATE;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool found = false;
    for (int i = 0; i < NOTIFY_MAX_SLOTS; i++) {
        if (s_slots[i].active && s_slots[i].priority == priority) {
            s_slots[i].active = false;
            found = true;
            break;
        }
    }
    xSemaphoreGive(s_mutex);

    if (!found) return ESP_ERR_NOT_FOUND;
    ESP_LOGI(TAG, "Notification cleared (priority %d)", priority);
    return ESP_OK;
}

esp_err_t notification_manager_clear_all(void)
{
    if (!s_initialised) return ESP_ERR_INVALID_STATE;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    for (int i = 0; i < NOTIFY_MAX_SLOTS; i++) {
        s_slots[i].active = false;
    }
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "All notifications cleared");
    return ESP_OK;
}

bool notification_manager_is_active(void)
{
    if (!s_initialised) return false;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    expire_slots();
    bool active = (find_winning_slot() != NULL);
    xSemaphoreGive(s_mutex);
    return active;
}

bool notification_manager_render(uint8_t *pixels, uint16_t num_leds,
                                 uint8_t lamp_brightness)
{
    if (!s_initialised) return false;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    expire_slots();
    notify_slot_t *winner = find_winning_slot();

    if (!winner) {
        xSemaphoreGive(s_mutex);
        return false;
    }

    notify_slot_t w = *winner;
    uint32_t elapsed_ticks = xTaskGetTickCount() - w.start_tick;
    /* Convert to approximate effect frames (30 FPS) */
    uint32_t notify_frame = (elapsed_ticks * 30) / (1000 / portTICK_PERIOD_MS);

    xSemaphoreGive(s_mutex);

    /* EH-09 (CW-13 parity): 0 means the lamp's brightness, or full when the
     * lamp is off. The caller applies no further dimmer, only the caps. */
    uint8_t bri = w.brightness;
    if (bri == 0) {
        bri = (lamp_brightness > 0) ? lamp_brightness : 255;
    }

    switch (w.effect) {
        case NOTIFY_FX_SOLID:
            render_solid(pixels, num_leds, w.color, bri);
            break;
        case NOTIFY_FX_PULSE:
            render_pulse(pixels, num_leds, w.color, bri, notify_frame);
            break;
        case NOTIFY_FX_FLASH:
            render_flash(pixels, num_leds, w.color, bri, notify_frame);
            break;
        case NOTIFY_FX_WIPE:
            render_wipe(pixels, num_leds, w.color, bri, notify_frame);
            break;
        default:
            render_solid(pixels, num_leds, w.color, bri);
            break;
    }

    return true;
}
