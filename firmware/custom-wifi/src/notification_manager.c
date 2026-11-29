// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Notification Manager Implementation
 *
 * 4-slot priority-based notification overlay with auto-timeout.
 * Integrates into the effects engine render loop via a weak-symbol hook.
 */

#include "notification_manager.h"
#include "effects_engine.h"
#include "effects_internal.h"   /* fx_sin8(), fx_scale8() */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include <string.h>

static const char *TAG = "notify";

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

/** Expire any timed-out slots. Call with mutex held. */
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

/** Find the winning (lowest priority number) active slot. Returns NULL if none. */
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
 * Notification Effect Renderers
 * ========================================================================= */


static void render_wipe(rgbw_color_t *px, uint16_t n, rgbw_color_t color,
                          uint8_t bri, uint32_t frame)
{
    /* Sweep one LED at a time over ~1s (30 frames for 11 LEDs = ~3 frames/LED) */
    uint16_t frames_per_led = 3;
    uint16_t total_wipe_frames = frames_per_led * n;
    uint16_t wipe_pos = frame / frames_per_led;

    for (uint16_t i = 0; i < n; i++) {
        if (i <= wipe_pos || frame >= total_wipe_frames) {
            /* Already wiped or wipe complete — show color */
            px[i].r = fx_scale8(color.r, bri);
            px[i].g = fx_scale8(color.g, bri);
            px[i].b = fx_scale8(color.b, bri);
            px[i].w = fx_scale8(color.w, bri);
        } else {
            /* Not yet wiped — black */
            px[i] = (rgbw_color_t){0, 0, 0, 0};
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
                                    rgbw_color_t color,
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

    /* Look for existing slot with same priority, or a free slot */
    int target = -1;
    for (int i = 0; i < NOTIFY_MAX_SLOTS; i++) {
        if (s_slots[i].active && s_slots[i].priority == priority) {
            target = i;  /* Replace existing */
            break;
        }
    }
    if (target < 0) {
        /* Expire stale slots first */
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

int notification_manager_active_count(void)
{
    if (!s_initialised) return 0;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    expire_slots();
    int count = 0;
    for (int i = 0; i < NOTIFY_MAX_SLOTS; i++) {
        if (s_slots[i].active) count++;
    }
    xSemaphoreGive(s_mutex);
    return count;
}

int notification_manager_get_slots(notify_slot_t *out_slots)
{
    if (!s_initialised || !out_slots) return 0;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    expire_slots();
    int count = 0;
    for (int i = 0; i < NOTIFY_MAX_SLOTS; i++) {
        if (s_slots[i].active) {
            out_slots[count++] = s_slots[i];
        }
    }
    xSemaphoreGive(s_mutex);
    return count;
}

bool notification_manager_render(rgbw_color_t *pixels,
                                  uint16_t num_leds,
                                  uint32_t frame)
{
    if (!s_initialised) return false;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    expire_slots();
    notify_slot_t *winner = find_winning_slot();

    if (!winner) {
        xSemaphoreGive(s_mutex);
        return false;
    }

    /* Copy winner data while holding the mutex */
    notify_slot_t w = *winner;
    /* Calculate frame offset relative to notification start */
    uint32_t elapsed_ticks = xTaskGetTickCount() - w.start_tick;
    uint32_t notify_frame = elapsed_ticks / (portTICK_PERIOD_MS > 0 ? portTICK_PERIOD_MS : 1);
    /* Convert to approximate effect frames (30 FPS) */
    notify_frame = (elapsed_ticks * 30) / (1000 / portTICK_PERIOD_MS);

    xSemaphoreGive(s_mutex);

    /* Use notification brightness if set; when 0 ("use current lamp brightness"),
     * query the lamp state and fall back to 255 if the lamp is off (CW-13). */
    uint8_t bri = w.brightness;
    if (bri == 0) {
        effects_state_t st = {0};
        if (effects_engine_get_state(&st) == ESP_OK && st.on && st.brightness > 0) {
            bri = st.brightness;
        } else {
            bri = 255;
        }
    }

    /* Construct a temporary state struct to pass to the shared effects engine.
     * We scale the requested color by the notification's specific brightness
     * before passing it, because the shared effects engine expects full-range
     * colours and scales by the global lamp brightness later in the pipeline. */
    effects_state_t notif_st = {0};
    notif_st.color1.r = fx_scale8(w.color.r, bri);
    notif_st.color1.g = fx_scale8(w.color.g, bri);
    notif_st.color1.b = fx_scale8(w.color.b, bri);
    notif_st.color1.w = fx_scale8(w.color.w, bri);
    notif_st.speed = 128;      /* Standard speed for pulse/flash */
    notif_st.intensity = 255;  /* Full depth modulation */

    /* Dispatch to the appropriate renderer */
    switch (w.effect) {
        case NOTIFY_FX_SOLID:
            fx_solid(pixels, num_leds, &notif_st, notify_frame, NULL, 0);
            break;
        case NOTIFY_FX_PULSE:
            fx_breathing(pixels, num_leds, &notif_st, notify_frame, NULL, 0);
            break;
        case NOTIFY_FX_FLASH:
            /* fx_alert treats intensity as duty cycle (intensity * period / 255);
             * 255 yields 100% duty (always on), so use 128 (~50% duty cycle). */
            notif_st.intensity = 128;
            fx_alert(pixels, num_leds, &notif_st, notify_frame, NULL, 0);
            break;
        case NOTIFY_FX_WIPE:
            /* Wipe is unique to notifications, so we use the local renderer */
            render_wipe(pixels, num_leds, w.color, bri, notify_frame);
            break;
        default:
            fx_solid(pixels, num_leds, &notif_st, notify_frame, NULL, 0);
            break;
    }

    return true;
}
