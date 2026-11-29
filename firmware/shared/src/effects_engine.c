// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Effects Engine Core
 *
 * Manages the effect state, runs the ~30 FPS render task, dispatches
 * to individual effect render functions, and pushes pixels to the
 * LED strip with brightness scaling and gamma correction.
 */

#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "effects_engine.h"
#include "effects_internal.h"
#include "lamp_nvs.h"

/*
 * Thermal cap — provided by thermal_manager (custom-wifi) or a stub when
 * the effects engine is used without the thermal manager (e.g. tests).
 * Returns a value in [0.0, 1.0] that is silently multiplied into the
 * render-time brightness without touching the user-visible state.
 *
 * We use a weak-symbol stub so the effects_engine component compiles
 * standalone; thermal_manager.c overrides it with the real value.
 */
extern float __attribute__((weak)) thermal_manager_get_cap(void);
static inline float get_thermal_cap(void)
{
    if (thermal_manager_get_cap) return thermal_manager_get_cap();
    return 1.0f; /* No thermal manager — full brightness */
}

/*
 * OTA transfer cap (BUG-18 / BUG-11, REQ §10.4) — set by a firmware's OTA
 * download hooks (≤0.20 while flash writes are in flight, 1.0 restored on
 * every terminal outcome). Multiplies into the render brightness alongside
 * the thermal cap; the user-visible brightness value is never touched.
 * volatile: written by the download task, read by the render task — a
 * single aligned float, so tearing is not a concern.
 */
static volatile float s_transfer_cap = 1.0f;

void effects_engine_set_transfer_cap(float cap)
{
    /* Clamp here as well as in fx_effective_brightness so the getter (and
     * any status surface built on it) never reports an out-of-range cap. */
    if (!(cap >= 0.0f)) cap = 0.0f;
    if (cap > 1.0f) cap = 1.0f;
    s_transfer_cap = cap;
}

float effects_engine_get_transfer_cap(void)
{
    return s_transfer_cap;
}

/*
 * Notification overlay — provided by custom-wifi (notification_manager.c)
 * and zigbee (main.c Identify blink). Returns true if an overlay is active
 * and overwrote the pixel buffer; when absent (effects-tuner, setup-portal,
 * host tests), resolves to NULL and skips the call. ESPHome uses its own
 * standalone copy and does not link effects_engine.c.
 */
extern bool __attribute__((weak)) notification_manager_render(
    rgbw_color_t *pixels, uint16_t num_leds, uint32_t frame);
static inline bool run_notification_hook(rgbw_color_t *px, uint16_t n, uint32_t f)
{
    if (notification_manager_render) return notification_manager_render(px, n, f);
    return false;
}

static const char *TAG = "fx-engine";

/* =========================================================================
 * Render Task Configuration
 * ========================================================================= */

#define FX_FPS            30
#define FX_FRAME_MS       (1000 / FX_FPS)
#define FX_TASK_STACK     4096
#define FX_TASK_PRIORITY  5
#define NVS_DEBOUNCE_MS   5000

/* =========================================================================
 * Gamma 2.2 Lookup Table (256 entries, input → corrected output)
 * ========================================================================= */

static const uint8_t s_gamma8[256] = {
      0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   0,   1,
      1,   1,   1,   1,   1,   1,   1,   1,   1,   2,   2,   2,   2,   2,   2,   2,
      3,   3,   3,   3,   3,   4,   4,   4,   4,   5,   5,   5,   5,   6,   6,   6,
      6,   7,   7,   7,   8,   8,   8,   9,   9,   9,  10,  10,  11,  11,  11,  12,
     12,  13,  13,  13,  14,  14,  15,  15,  16,  16,  17,  17,  18,  18,  19,  19,
     20,  20,  21,  22,  22,  23,  23,  24,  25,  25,  26,  26,  27,  28,  28,  29,
     30,  30,  31,  32,  33,  33,  34,  35,  35,  36,  37,  38,  39,  39,  40,  41,
     42,  43,  43,  44,  45,  46,  47,  48,  49,  49,  50,  51,  52,  53,  54,  55,
     56,  57,  58,  59,  60,  61,  62,  63,  64,  65,  66,  67,  68,  69,  70,  71,
     73,  74,  75,  76,  77,  78,  79,  81,  82,  83,  84,  85,  87,  88,  89,  90,
     91,  93,  94,  95,  97,  98,  99, 100, 102, 103, 105, 106, 107, 109, 110, 111,
    113, 114, 116, 117, 119, 120, 121, 123, 124, 126, 127, 129, 130, 132, 133, 135,
    137, 138, 140, 141, 143, 145, 146, 148, 149, 151, 153, 154, 156, 158, 159, 161,
    163, 165, 166, 168, 170, 172, 173, 175, 177, 179, 181, 182, 184, 186, 188, 190,
    192, 194, 196, 197, 199, 201, 203, 205, 207, 209, 211, 213, 215, 217, 219, 221,
    223, 225, 227, 229, 231, 234, 236, 238, 240, 242, 244, 246, 248, 251, 253, 255,
};

/* =========================================================================
 * Effect Dispatch Table
 * ========================================================================= */

static const effect_fn_t s_effect_fns[EFFECT_COUNT] = {
    [EFFECT_SOLID]       = fx_solid,
    [EFFECT_BREATHING]   = fx_breathing,
    [EFFECT_COLOR_CYCLE] = fx_color_cycle,
    [EFFECT_SPARKLE]     = fx_sparkle,
    [EFFECT_CANDLE]      = fx_candle,
    [EFFECT_ALERT]       = fx_alert,
    [EFFECT_RAW]         = fx_raw,
};

/* =========================================================================
 * Name Tables
 * ========================================================================= */

static const char *s_effect_names[EFFECT_COUNT] = {
    [EFFECT_SOLID]       = "Solid",
    [EFFECT_BREATHING]   = "Breathing",
    [EFFECT_COLOR_CYCLE] = "Color Cycle",
    [EFFECT_SPARKLE]     = "Sparkle",
    [EFFECT_CANDLE]      = "Candle",
    [EFFECT_ALERT]       = "Alert",
    [EFFECT_RAW]         = "Raw",
};

/* =========================================================================
 * Effect Metadata Table — per-effect parameter rules
 *
 * Speed and intensity are fixed. UIs consult this to know which
 * controls to expose (colour picker, etc.).
 * ========================================================================= */

static const effect_meta_t s_effect_meta[EFFECT_COUNT] = {
    [EFFECT_SOLID]       = { .speed =   0, .intensity = 128, .color_user_settable = true  },
    [EFFECT_BREATHING]   = { .speed = 106, .intensity = 173, .color_user_settable = true  },
    [EFFECT_COLOR_CYCLE] = { .speed = 106, .intensity = 173, .color_user_settable = false },
    [EFFECT_SPARKLE]     = { .speed = 188, .intensity =  68, .color_user_settable = true  },
    [EFFECT_CANDLE]      = { .speed = 200, .intensity = 197, .color_user_settable = false },
    [EFFECT_ALERT]       = { .speed =  90, .intensity = 180, .color_user_settable = true  },
    [EFFECT_RAW]         = { .speed =   0, .intensity =   0, .color_user_settable = false },
};

const effect_meta_t *effects_engine_get_meta(effect_id_t id)
{
    if (id >= EFFECT_COUNT) return &s_effect_meta[EFFECT_SOLID];
    return &s_effect_meta[id];
}



/* =========================================================================
 * Module State
 * ========================================================================= */

static bool               s_initialised  = false;
static effects_engine_config_t s_config  = {0};
static effects_state_t    s_state        = {0};
static SemaphoreHandle_t  s_mutex        = NULL;
static TaskHandle_t       s_task         = NULL;

/* Published pixel buffer — the last COMPLETE frame the effect produced
 * (pre-brightness, pre-gamma).  Read under s_mutex by
 * effects_engine_get_rendered_pixels() and by the transition snapshot in
 * effects_engine_set_state_with_transition().
 *
 * Never write to this directly from the render loop.  The render loop builds
 * each frame in s_frame and publishes it here in one memcpy under the mutex —
 * see render_frame().  Writing it incrementally was the original defect: a
 * reader holding the mutex could still observe a half-built frame, because the
 * mutex only excluded other *readers*, not the unlocked render write. */
static rgbw_color_t      *s_pixels       = NULL;

/* Render scratch buffer — private to the render task.  The effect function
 * and the notification overlay write here, unlocked and free of contention;
 * the finished frame is then published into s_pixels. */
static rgbw_color_t      *s_frame        = NULL;

/* Raw pixel buffer — written by API callers, read by fx_raw() */
static rgbw_color_t      *s_raw_pixels   = NULL;

/* Last-sent pixel buffer — used to skip redundant led_strip_refresh() calls.
 * On single-core ESP32-C6, radio ISRs (Wi-Fi / Zigbee 802.15.4) can preempt
 * the RMT data stream, corrupting pixel data.  By only refreshing when the
 * output actually changes, static effects avoid repeated corruption.
 *
 * However, the *first* refresh after a state change can still be glitched.
 * To recover, s_refresh_countdown forces several consecutive refreshes after
 * every state transition so that at least one clean frame overwrites any
 * single-frame RMT corruption. */
static rgbw_color_t      *s_last_pixels  = NULL;
static bool               s_force_refresh = true;

/* Number of additional frames to force-refresh after a state transition.
 * Ensures RMT corruption from a single ISR hit is overwritten. */
#define REFRESH_SETTLE_FRAMES  3
static uint8_t            s_refresh_countdown = 0;

/* Effect work buffer (persistent across frames, zeroed on effect change) */
static uint8_t           *s_work         = NULL;
static uint16_t           s_work_size    = 0;

/* Track which effect was rendered last to detect changes */
static effect_id_t        s_last_effect  = EFFECT_COUNT;

/* Track on/off to detect transitions */
static bool               s_was_on       = false;

/* One-shot: has any lit frame been pushed since boot? (BUG-245 diagnostic) */
static bool               s_boot_lit_logged = false;

/* Track notification state to force refresh on boundaries */
static bool               s_notify_was_active = false;

/* NVS debounce tracking. The deadline is a tick count, so it wraps every
 * ~49 days; s_nvs_dirty, not a zero deadline, says a save is pending. */
static uint32_t           s_nvs_save_time= 0;
static bool               s_nvs_dirty    = false;

/* SH-12: compare by signed distance, which is right across the TickType_t
 * wrap. The old `now > deadline` held off a save set just before the wrap
 * until the counter came round again (~49 days). */
static inline bool nvs_save_due(bool dirty, uint32_t now, uint32_t deadline)
{
    return dirty && (int32_t)(now - deadline) >= 0;
}

/* =========================================================================
 * Transition State
 *
 * Cross-fade interpolation between two pixel states.  The snapshot
 * captures the pre-gamma (but post-brightness-scale) pixel values at
 * the moment a transition begins.  Each frame, the render loop blends
 * the snapshot toward the new effect's output in this linear space,
 * then passes the result through the gamma LUT.
 * ========================================================================= */

static rgbw_color_t      *s_trans_from       = NULL;   /* snapshot buffer (num_leds entries) */
static uint16_t           s_trans_frames_total = 0;    /* total frames for this transition */
static uint16_t           s_trans_frames_rem   = 0;    /* frames remaining (0 = no transition) */

/* BUG-334: a level fade. A transition that starts and ends in EFFECT_RAW can
 * only change brightness and on/off — the pixels belong to the host. Such a
 * fade interpolates the brightness LEVEL and applies it to whatever raw frame
 * is current, instead of blending a frozen snapshot, and a raw write does not
 * cancel it. That is what lets a host stream choreography at 30 FPS while a
 * `POST /api/state {"brightness": 0, "transition": 800}` fades it out: the
 * pixel blend would have faded the snapshot taken at the start, not the live
 * frames, and the first raw write cancelled it anyway. */
static bool               s_trans_level        = false;
static uint8_t            s_trans_level_from   = 0;    /* effective level at start (0 when off) */
static uint8_t            s_trans_level_to     = 0;    /* effective level at end (0 when off)   */

/* Warm-white brightness boost — RGB supplement coefficients per level.
 * Each entry is {r_frac, g_frac}: the fraction of W to add to R and G.
 * A touch of red+green produces warm light that supplements the WW die
 * without shifting the color temperature noticeably. */
static const float s_ww_boost_coeff[WW_BOOST_COUNT][2] = {
    [WW_BOOST_OFF]    = { 0.00f, 0.00f },  /* No change */
    [WW_BOOST_LOW]    = { 0.40f, 0.28f },  /* ~40% supplement */
    [WW_BOOST_MEDIUM] = { 0.60f, 0.42f },  /* ~60% supplement */
    [WW_BOOST_HIGH]   = { 0.85f, 0.60f },  /* ~85% supplement */
};

/* Cross-fade blend of one channel: from + (to - from) * elapsed / total.
 * Factored out of render_frame() so the host tests run the shipped arithmetic
 * (SH-21). The caller guarantees total > 0 and elapsed < total. */
static inline uint8_t fx_lerp_channel(uint8_t from, uint8_t to,
                                      uint16_t elapsed, uint16_t total)
{
    return (uint8_t)(from + (int16_t)(to - from) * elapsed / total);
}

/* Warm-white boost: supplement a W-lit pixel with warm-tinted RGB, only at
 * full brightness. Shared by render_frame() and the cross-fade snapshot so the
 * two cannot drift; both callers have already range-checked boost (SH-21). */
static inline void fx_apply_ww_boost(uint8_t *px_r, uint8_t *px_g, uint8_t px_w,
                                     ww_boost_level_t boost, uint8_t brightness)
{
    if (boost != WW_BOOST_OFF && px_w > 0 && brightness == 255) {
        float r_add = px_w * s_ww_boost_coeff[boost][0];
        float g_add = px_w * s_ww_boost_coeff[boost][1];
        uint16_t r_sum = *px_r + (uint8_t)r_add;
        uint16_t g_sum = *px_g + (uint8_t)g_add;
        *px_r = r_sum > 255 ? 255 : (uint8_t)r_sum;
        *px_g = g_sum > 255 ? 255 : (uint8_t)g_sum;
    }
}

/* =========================================================================
 * Render Task
 * ========================================================================= */

/* Render exactly one frame.  Split out of render_task() so that a host test
 * can step the render loop deterministically — the task itself is a while(1)
 * and cannot be called from a test.  *frame is the animation frame counter and
 * is advanced here, matching the original loop. */
static void render_frame(uint32_t *frame)
{
    /* ---- Snapshot the state under the mutex ---- */
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    effects_state_t state = s_state;
    bool level_fading = s_trans_level && s_trans_frames_rem > 0;
    xSemaphoreGive(s_mutex);

    /* Clear the scratch buffer for this frame.  Everything below builds
     * the frame in s_frame; s_pixels still holds the last complete frame
     * and is not touched until the publish at the end of this block. */
    memset(s_frame, 0, sizeof(rgbw_color_t) * s_config.num_leds);

    if (state.on || s_trans_frames_rem > 0) {
        /* Detect effect change → clear work buffer */
        if (state.effect != s_last_effect) {
            /* Only clear the work buffer if NOT transitioning.
             * During transitions, the blend masks the effect output,
             * so the work buffer state doesn't matter until the
             * transition completes. */
            if (s_trans_frames_rem == 0) {
                memset(s_work, 0, s_work_size);
            }
            s_last_effect = state.effect;
            if (s_trans_frames_rem == 0) {
                s_force_refresh = true;
                s_refresh_countdown = REFRESH_SETTLE_FRAMES;
            }
            ESP_LOGD(TAG, "Effect changed to: %s",
                     effects_engine_effect_name(state.effect));
        }

        /* Dispatch to the active effect — but only if on.
         * When off (but transitioning), leave s_frame as black;
         * the blend will fade from the snapshot toward black.
         * A level fade (BUG-334) is the exception: it scales the live raw
         * frame toward black, so the raw frame must still be produced. */
        if (state.on || level_fading) {
            if (state.effect < EFFECT_COUNT && s_effect_fns[state.effect]) {
                s_effect_fns[state.effect](s_frame, s_config.num_leds,
                                           &state, *frame,
                                           s_work, s_work_size);
            }
        }
    }

    /* --- Notification overlay (CW-13) ---
     * If a notification is active, it overwrites the pixel buffer even when
     * the lamp is off.  The underlying effect continues running (frame
     * counter advances), so when the notification expires, the effect resumes
     * seamlessly. */
    bool notify_active = run_notification_hook(s_frame, s_config.num_leds, *frame);
    if (notify_active != s_notify_was_active) {
        /* Notification state changed — force multiple refreshes
         * to overcome potential RMT corruption from Wi-Fi ISRs. */
        s_force_refresh = true;
        s_refresh_countdown = REFRESH_SETTLE_FRAMES;
        s_notify_was_active = notify_active;
    }

    /* When a transition or notification is active, always render — even when
     * state.on is false. */
    bool should_render = state.on || s_trans_frames_rem > 0 || notify_active;

    if (should_render) {
        s_was_on = true;

        /* Apply global brightness + thermal cap + WW boost, producing
         * linear (pre-gamma) pixel values.  If a transition is active,
         * blend between the snapshot and this frame before gamma. */
        float thermal_cap = get_thermal_cap();
        ww_boost_level_t boost = notify_active ? WW_BOOST_OFF : state.ww_boost;
        if (boost >= WW_BOOST_COUNT) boost = WW_BOOST_OFF;
        bool pixels_changed = s_force_refresh;

        /* Publish this frame and snapshot the transition progress — both
         * under one acquisition of the mutex.
         *
         * The frame is now complete (effect + notification overlay), so this
         * memcpy is the single point at which s_pixels changes.  Readers hold
         * the same mutex, so they see either the whole previous frame or the
         * whole new one, never a mixture of the two. */
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        memcpy(s_pixels, s_frame, sizeof(rgbw_color_t) * s_config.num_leds);
        uint16_t t_rem   = s_trans_frames_rem;
        uint16_t t_total = s_trans_frames_total;
        bool     t_level = s_trans_level;
        uint8_t  t_level_from = s_trans_level_from;
        uint8_t  t_level_to   = s_trans_level_to;
        if (t_rem > 0) s_trans_frames_rem--;
        xSemaphoreGive(s_mutex);

        /* The brightness this frame is drawn at. Normally the target
         * brightness; during a level fade, the interpolated level.
         * Notifications pre-scale their colour by their own brightness, so
         * frame_bri stays at 255 (still subject to thermal/transfer caps). */
        uint8_t frame_bri = notify_active ? 255 : state.brightness;
        bool    pixel_blend = !notify_active && (t_rem > 0 && t_total > 0 && s_trans_from);
        if (pixel_blend && t_level) {
            uint16_t elapsed = t_total - t_rem;
            frame_bri = t_level_from +
                (int16_t)(t_level_to - t_level_from) * elapsed / t_total;
            pixel_blend = false;
        }

        for (uint16_t i = 0; i < s_config.num_leds; i++) {
            /* --- Warm-white boost: blend RGB into W-dominant pixels ---
             * When the pixel uses the dedicated W channel (W > 0) and
             * boost is enabled, supplement with warm-tinted RGB
             * proportional to the W value. This lights the idle RGB
             * dies to increase total output. */
            uint8_t px_r = s_frame[i].r;
            uint8_t px_g = s_frame[i].g;
            uint8_t px_b = s_frame[i].b;
            uint8_t px_w = s_frame[i].w;
            fx_apply_ww_boost(&px_r, &px_g, px_w, boost, frame_bri);

            /* Scale by user brightness (0-255) under the caps */
            uint8_t scaled_bri = fx_effective_brightness(
                frame_bri, thermal_cap, s_transfer_cap);
            uint8_t lin_r = fx_scale8(px_r, scaled_bri);
            uint8_t lin_g = fx_scale8(px_g, scaled_bri);
            uint8_t lin_b = fx_scale8(px_b, scaled_bri);
            uint8_t lin_w = fx_scale8(px_w, scaled_bri);

            /* --- Cross-fade transition (linear space) ---
             * Blend from the snapshot toward the current frame's output.
             * progress = 0.0 at start → 1.0 when complete. */
            if (pixel_blend) {
                /* How far along: (total - remaining) / total */
                uint16_t elapsed = t_total - t_rem;
                /* Integer blend:  out = from + (to - from) * elapsed / total */
                lin_r = fx_lerp_channel(s_trans_from[i].r, lin_r, elapsed, t_total);
                lin_g = fx_lerp_channel(s_trans_from[i].g, lin_g, elapsed, t_total);
                lin_b = fx_lerp_channel(s_trans_from[i].b, lin_b, elapsed, t_total);
                lin_w = fx_lerp_channel(s_trans_from[i].w, lin_w, elapsed, t_total);
            }

            /* Apply gamma correction */
            uint8_t r = s_gamma8[lin_r];
            uint8_t g = s_gamma8[lin_g];
            uint8_t b = s_gamma8[lin_b];
            uint8_t w = s_gamma8[lin_w];
            led_strip_set_pixel_rgbw(s_config.led_strip, i, r, g, b, w);

            /* Check if this pixel differs from what was last sent */
            if (!pixels_changed &&
                (s_last_pixels[i].r != r || s_last_pixels[i].g != g ||
                 s_last_pixels[i].b != b || s_last_pixels[i].w != w)) {
                pixels_changed = true;
            }
            s_last_pixels[i] = (rgbw_color_t){ .r = r, .g = g, .b = b, .w = w };
        }

        /* Only refresh the strip when output has changed, OR when
         * the settle countdown is active after a state transition.
         * The countdown ensures that a single ISR-corrupted frame
         * is overwritten by subsequent clean frames. */
        if (pixels_changed || s_refresh_countdown > 0) {
            led_strip_refresh(s_config.led_strip);
            s_force_refresh = false;
            if (s_refresh_countdown > 0) s_refresh_countdown--;

            /* One-shot boot diagnostic (BUG-245): the first frame that
             * actually lights the strip since boot. The HIL power-on
             * tests assert this line is ABSENT after a reboot in
             * "Always Off" — it is the only observable a test has for
             * "the lamp never came on", so keep the text stable. */
            if (!s_boot_lit_logged && state.on) {
                s_boot_lit_logged = true;
                ESP_LOGI(TAG, "First lit frame since boot (effect=%s bri=%u)",
                         effects_engine_effect_name(state.effect),
                         (unsigned)state.brightness);
            }
        }

        (*frame)++;
    } else {
        /* LEDs off — clear strip once then idle */
        if (s_was_on) {
            led_strip_clear(s_config.led_strip);
            memset(s_last_pixels, 0, sizeof(rgbw_color_t) * s_config.num_leds);
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            memset(s_pixels, 0, sizeof(rgbw_color_t) * s_config.num_leds);
            xSemaphoreGive(s_mutex);
            s_was_on = false;
            s_last_effect = EFFECT_COUNT; /* force work-buf clear on next on */
            s_force_refresh = true;       /* ensure first on-frame refreshes */
            s_refresh_countdown = REFRESH_SETTLE_FRAMES;
            ESP_LOGD(TAG, "LEDs off — strip cleared");
        }
    }
}

static void render_task(void *arg)
{
    (void)arg;
    uint32_t frame = 0;

    ESP_LOGI(TAG, "Render task started (%d FPS, %d LEDs)",
             FX_FPS, s_config.num_leds);

    while (1) {
        render_frame(&frame);

        vTaskDelay(pdMS_TO_TICKS(FX_FRAME_MS));
        
        /* ---- Save state to NVS if debounced timer expired ----
         * Skip save when in EFFECT_RAW — raw mode is ephemeral. */
        uint32_t save_time = 0;
        bool nvs_dirty = false;
        effects_state_t save_state;
        xSemaphoreTake(s_mutex, portMAX_DELAY);
        save_time = s_nvs_save_time;
        nvs_dirty = s_nvs_dirty;
        save_state = s_state;
        xSemaphoreGive(s_mutex);

        if (nvs_save_due(nvs_dirty, (uint32_t)xTaskGetTickCount(), save_time)) {
            xSemaphoreTake(s_mutex, portMAX_DELAY);
            s_nvs_save_time = 0; /* Reset timer */
            s_nvs_dirty = false;
            xSemaphoreGive(s_mutex);

            if (save_state.effect == EFFECT_RAW) {
                ESP_LOGD(TAG, "Skipping NVS save — EFFECT_RAW is ephemeral");
            } else {
                nvs_handle_t handle;
                if (nvs_open(NVS_NS_FX_ENGINE, NVS_READWRITE, &handle) == ESP_OK) {
                    if (nvs_set_blob(handle, NVS_KEY_FX_STATE, &save_state, sizeof(effects_state_t)) == ESP_OK) {
                        nvs_commit(handle);
                        ESP_LOGI(TAG, "State permanently saved to NVS");
                    }
                    nvs_close(handle);
                } else {
                    ESP_LOGE(TAG, "Failed to open NVS to save state");
                }
            }
        }
    }
}

/* =========================================================================
 * Public API
 * ========================================================================= */

esp_err_t effects_engine_init(const effects_engine_config_t *config)
{
    if (s_initialised) {
        ESP_LOGW(TAG, "Already initialised");
        return ESP_ERR_INVALID_STATE;
    }
    if (!config || !config->led_strip || config->num_leds == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    s_config = *config;

    /* Allocate pixel buffers (published frame + render scratch + last-sent
     * for dirty detection) */
    s_pixels = calloc(config->num_leds, sizeof(rgbw_color_t));
    s_frame = calloc(config->num_leds, sizeof(rgbw_color_t));
    s_last_pixels = calloc(config->num_leds, sizeof(rgbw_color_t));
    s_trans_from = calloc(config->num_leds, sizeof(rgbw_color_t));
    s_raw_pixels = calloc(config->num_leds, sizeof(rgbw_color_t));
    if (!s_pixels || !s_frame || !s_last_pixels || !s_trans_from || !s_raw_pixels) {
        ESP_LOGE(TAG, "Failed to allocate pixel buffers (%u bytes each)",
                 (unsigned)(config->num_leds * sizeof(rgbw_color_t)));
        free(s_pixels); s_pixels = NULL;
        free(s_frame); s_frame = NULL;
        free(s_last_pixels); s_last_pixels = NULL;
        free(s_trans_from); s_trans_from = NULL;
        free(s_raw_pixels); s_raw_pixels = NULL;
        return ESP_ERR_NO_MEM;
    }
    s_force_refresh = true;

    /* Allocate work buffer — sized for the most demanding effect
     * (Candle needs 3 bytes per LED for Warm Glow state) */
    s_work_size = config->num_leds * 3;
    s_work = calloc(s_work_size, 1);
    if (!s_work) {
        free(s_pixels);
        s_pixels = NULL;
        free(s_frame);
        s_frame = NULL;
        ESP_LOGE(TAG, "Failed to allocate work buffer");
        return ESP_ERR_NO_MEM;
    }

    /* Mutex */
    s_mutex = xSemaphoreCreateMutex();
    if (!s_mutex) {
        free(s_pixels); s_pixels = NULL;
        free(s_frame); s_frame = NULL;
        free(s_last_pixels); s_last_pixels = NULL;
        free(s_work);   s_work = NULL;
        return ESP_ERR_NO_MEM;
    }

    /* Default state: solid warm white, full brightness */
    s_state = (effects_state_t){
        .on         = false,
        .effect     = EFFECT_SOLID,
        .speed      = 128,
        .intensity  = 128,
        .color1     = COLOR_WHITE_WW,
        .color2     = COLOR_BLACK,
        .brightness = 255,
    };

    /* Attempt to load persisted state from NVS */
    nvs_handle_t nvs_handle;
    if (nvs_open(NVS_NS_FX_ENGINE, NVS_READONLY, &nvs_handle) == ESP_OK) {
        effects_state_t loaded_state;
        size_t required_size = sizeof(effects_state_t);
        if (nvs_get_blob(nvs_handle, NVS_KEY_FX_STATE, &loaded_state, &required_size) == ESP_OK) {
            if (required_size == sizeof(effects_state_t)) {
                /* Bounds-check effect ID: if it references a deleted or
                 * API-only effect, fall back to Solid.  This handles
                 * NVS migration gracefully. */
                if (loaded_state.effect >= EFFECT_COUNT ||
                    loaded_state.effect == EFFECT_RAW) {
                    ESP_LOGW(TAG, "NVS effect %d out of range or raw, defaulting to Solid",
                             loaded_state.effect);
                    loaded_state.effect = EFFECT_SOLID;
                }
                s_state = loaded_state;
                ESP_LOGI(TAG, "Loaded previous state from NVS");
            }
        }
        nvs_close(nvs_handle);
    }

    /* Power-on behavior (REQ §9.1, BUG-245): resolve the boot on/off state
     * HERE, before the render task exists, so the very first frame the strip
     * ever sees is already the right one. Doing this after
     * effects_engine_start() lets the priority-5 render task push the
     * restored (lit) frame first — the flash this bug is about.
     *
     * When the policy changes the restored state, schedule an NVS save so a
     * later switch back to "restore" reflects what the lamp actually did
     * (matches the pre-fix behaviour, where set_on() scheduled the save). */
    {
        bool boot_on = lamp_boot_power_resolve(config->boot_power, s_state.on);
        if (boot_on != s_state.on) {
            s_state.on = boot_on;
            s_nvs_save_time = xTaskGetTickCount() + pdMS_TO_TICKS(NVS_DEBOUNCE_MS);
            s_nvs_dirty = true;
        }
        ESP_LOGI(TAG, "Power-on behavior: %s -> on=%d",
                 lamp_boot_power_name(config->boot_power), (int)s_state.on);
    }

    /* Seed the PRNG with a timer reading for some entropy */
    fx_random_seed((uint32_t)esp_timer_get_time());

    s_initialised = true;
    ESP_LOGI(TAG, "Initialised (%u LEDs, %u bytes pixel buf, %u bytes work buf)",
             config->num_leds,
             (unsigned)(config->num_leds * sizeof(rgbw_color_t)),
             s_work_size);

    return ESP_OK;
}

esp_err_t effects_engine_start(void)
{
    if (!s_initialised) return ESP_ERR_INVALID_STATE;
    if (s_task) {
        ESP_LOGW(TAG, "Render task already running");
        return ESP_ERR_INVALID_STATE;
    }

    BaseType_t ret = xTaskCreate(render_task, "fx_render",
                                  FX_TASK_STACK, NULL,
                                  FX_TASK_PRIORITY, &s_task);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "Failed to create render task");
        return ESP_FAIL;
    }

    return ESP_OK;
}

esp_err_t effects_engine_stop(void)
{
    if (!s_initialised || !s_task) return ESP_ERR_INVALID_STATE;

    vTaskDelete(s_task);
    s_task = NULL;

    /* Clear the strip */
    led_strip_clear(s_config.led_strip);
    ESP_LOGI(TAG, "Render task stopped");

    return ESP_OK;
}

/* ---- State access (all mutex-protected) ---- */

esp_err_t effects_engine_set_state(const effects_state_t *state)
{
    if (!s_initialised || !state) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_state = *state;
    s_trans_frames_rem = 0;  /* Cancel any in-progress transition */
    s_nvs_save_time = xTaskGetTickCount() + pdMS_TO_TICKS(NVS_DEBOUNCE_MS);
    s_nvs_dirty = true;
    s_force_refresh = true; /* State changed — force next frame to refresh */
    s_refresh_countdown = REFRESH_SETTLE_FRAMES;
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "State set: on=%d effect=%s bri=%d speed=%d int=%d",
             state->on,
             effects_engine_effect_name(state->effect),
             state->brightness, state->speed, state->intensity);
    return ESP_OK;
}

esp_err_t effects_engine_set_state_with_transition(const effects_state_t *state,
                                                    uint16_t transition_ms)
{
    if (!s_initialised || !state) return ESP_ERR_INVALID_ARG;
    if (transition_ms == 0) {
        return effects_engine_set_state(state);
    }

    /* Clamp to max */
    if (transition_ms > FX_TRANSITION_MAX_MS) {
        transition_ms = FX_TRANSITION_MAX_MS;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);

    /* Snapshot current linear (pre-gamma) pixel values.
     * We need to compute the same brightness + ww_boost scaling that the
     * render loop applies, so the snapshot matches the currently visible output.
     * We read the existing s_pixels (effect output) and apply the same math.
     *
     * s_pixels is the last COMPLETE frame (published under this same mutex by
     * render_frame()), so the cross-fade always starts from a frame that was
     * really shown.  Reading a partially-rendered buffer here used to be able
     * to seed the fade with a frame that never existed — a visible glitch,
     * not just a wrong diagnostic reading. */
    float thermal_cap = get_thermal_cap();
    ww_boost_level_t boost = s_state.ww_boost;
    if (boost >= WW_BOOST_COUNT) boost = WW_BOOST_OFF;
    uint8_t scaled_bri = fx_effective_brightness(
        s_state.brightness, thermal_cap, s_transfer_cap);

    for (uint16_t i = 0; i < s_config.num_leds; i++) {
        uint8_t px_r = s_pixels[i].r;
        uint8_t px_g = s_pixels[i].g;
        uint8_t px_b = s_pixels[i].b;
        uint8_t px_w = s_pixels[i].w;
        fx_apply_ww_boost(&px_r, &px_g, px_w, boost, s_state.brightness);
        s_trans_from[i].r = fx_scale8(px_r, scaled_bri);
        s_trans_from[i].g = fx_scale8(px_g, scaled_bri);
        s_trans_from[i].b = fx_scale8(px_b, scaled_bri);
        s_trans_from[i].w = fx_scale8(px_w, scaled_bri);
    }

    /* BUG-334: raw → raw is a level fade (see s_trans_level). */
    uint8_t level_now = s_state.on ? s_state.brightness : 0;
    if (s_trans_level && s_trans_frames_rem > 0 && s_trans_frames_total > 0) {
        /* A level fade is being replaced mid-way: start from the level the
         * lamp is showing, not the old fade's target, or it would jump. */
        uint16_t elapsed = s_trans_frames_total - s_trans_frames_rem;
        level_now = s_trans_level_from +
            (int16_t)(s_trans_level_to - s_trans_level_from) * elapsed / s_trans_frames_total;
    }
    s_trans_level      = (s_state.effect == EFFECT_RAW && state->effect == EFFECT_RAW);
    s_trans_level_from = level_now;
    s_trans_level_to   = state->on  ? state->brightness  : 0;

    /* Set the transition timing */
    s_trans_frames_total = transition_ms / FX_FRAME_MS;
    if (s_trans_frames_total == 0) s_trans_frames_total = 1;
    s_trans_frames_rem = s_trans_frames_total;

    /* Apply the new target state */
    s_state = *state;
    s_nvs_save_time = xTaskGetTickCount() + pdMS_TO_TICKS(NVS_DEBOUNCE_MS);
    s_nvs_dirty = true;
    /* NOTE: Do NOT set s_force_refresh here. During transitions, the blend
     * produces changing pixel values every frame, so pixels_changed is
     * naturally true. Forcing a refresh on the first frame can push a
     * partially-rendered frame through the RMT if a Wi-Fi ISR hits,
     * causing a visible flash. The blend will smooth it out naturally. */

    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "State set with %ums transition (%u frames): on=%d effect=%s bri=%d",
             transition_ms, s_trans_frames_total,
             state->on,
             effects_engine_effect_name(state->effect),
             state->brightness);
    return ESP_OK;
}

esp_err_t effects_engine_get_state(effects_state_t *out_state)
{
    if (!s_initialised || !out_state) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    *out_state = s_state;
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

/* ---- Convenience setters ---- */

#define FX_SET_FIELD(field, value) do {                \
    if (!s_initialised) return ESP_ERR_INVALID_STATE;  \
    xSemaphoreTake(s_mutex, portMAX_DELAY);            \
    s_state.field = (value);                           \
    s_nvs_save_time = xTaskGetTickCount() + pdMS_TO_TICKS(NVS_DEBOUNCE_MS); \
    s_nvs_dirty = true;                                \
    xSemaphoreGive(s_mutex);                           \
    return ESP_OK;                                     \
} while (0)

esp_err_t effects_engine_set_on(bool on) {
    if (!s_initialised) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_state.on = on;
    s_nvs_save_time = xTaskGetTickCount() + pdMS_TO_TICKS(NVS_DEBOUNCE_MS);
    s_nvs_dirty = true;
    xSemaphoreGive(s_mutex);
    return ESP_OK;
}

esp_err_t effects_engine_set_effect(effect_id_t e)   { FX_SET_FIELD(effect, e); }
esp_err_t effects_engine_set_speed(uint8_t v)        { FX_SET_FIELD(speed, v); }
esp_err_t effects_engine_set_intensity(uint8_t v)    { FX_SET_FIELD(intensity, v); }
esp_err_t effects_engine_set_color1(rgbw_color_t c)  { FX_SET_FIELD(color1, c); }
esp_err_t effects_engine_set_color2(rgbw_color_t c)  { FX_SET_FIELD(color2, c); }
esp_err_t effects_engine_set_brightness(uint8_t v)   { FX_SET_FIELD(brightness, v); }

/* ---- Name lookups ---- */

const char *effects_engine_effect_name(effect_id_t id)
{
    return (id < EFFECT_COUNT) ? s_effect_names[id] : "Unknown";
}

/* =========================================================================
 * EFFECT_RAW — Render Function
 *
 * Simply copies the raw pixel buffer into the frame buffer.
 * The raw buffer is written by external callers via set_raw_pixels().
 * ========================================================================= */

void fx_raw(rgbw_color_t *px, uint16_t n, const effects_state_t *st,
            uint32_t f, uint8_t *w, uint16_t ws)
{
    (void)st; (void)f; (void)w; (void)ws;
    if (s_raw_pixels) {
        memcpy(px, s_raw_pixels, n * sizeof(rgbw_color_t));
    }
}

/* =========================================================================
 * Raw Pixel Public API
 * ========================================================================= */

esp_err_t effects_engine_set_raw_pixels(const rgbw_color_t *pixels, uint16_t count)
{
    if (!s_initialised || !pixels) return ESP_ERR_INVALID_ARG;
    if (count > s_config.num_leds) count = s_config.num_leds;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(s_raw_pixels, pixels, count * sizeof(rgbw_color_t));
    s_state.effect = EFFECT_RAW;
    /* Cancel an in-progress cross-fade — but not a level fade (BUG-334),
     * which is defined to run over whatever frames arrive. */
    if (!s_trans_level) s_trans_frames_rem = 0;
    s_force_refresh = true;
    s_refresh_countdown = REFRESH_SETTLE_FRAMES;
    /* Do NOT trigger NVS save — raw mode is ephemeral */
    xSemaphoreGive(s_mutex);

    ESP_LOGD(TAG, "Raw pixels set (%u LEDs)", count);
    return ESP_OK;
}

esp_err_t effects_engine_set_raw_pixel(uint16_t index, rgbw_color_t color)
{
    if (!s_initialised) return ESP_ERR_INVALID_STATE;
    if (index >= s_config.num_leds) return ESP_ERR_INVALID_ARG;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_raw_pixels[index] = color;
    s_state.effect = EFFECT_RAW;
    if (!s_trans_level) s_trans_frames_rem = 0;   /* BUG-334: see set_raw_pixels */
    s_force_refresh = true;
    s_refresh_countdown = REFRESH_SETTLE_FRAMES;
    xSemaphoreGive(s_mutex);

    return ESP_OK;
}

esp_err_t effects_engine_get_rendered_pixels(rgbw_color_t *out_pixels, uint16_t num_leds)
{
    if (!s_initialised || !out_pixels) return ESP_ERR_INVALID_ARG;
    uint16_t count = (num_leds < s_config.num_leds) ? num_leds : s_config.num_leds;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(out_pixels, s_pixels, count * sizeof(rgbw_color_t));
    xSemaphoreGive(s_mutex);

    return ESP_OK;
}

esp_err_t effects_engine_get_raw_pixels(rgbw_color_t *out_pixels, uint16_t num_leds)
{
    if (!s_initialised || !out_pixels) return ESP_ERR_INVALID_ARG;
    uint16_t count = (num_leds < s_config.num_leds) ? num_leds : s_config.num_leds;

    /* Same mutex the raw setters take, so a copy never straddles a write. */
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(out_pixels, s_raw_pixels, count * sizeof(rgbw_color_t));
    xSemaphoreGive(s_mutex);

    return ESP_OK;
}

#if CONFIG_SMARTLAMP_TEST_API
esp_err_t effects_engine_get_output_pixels(rgbw_color_t *out_pixels, uint16_t num_leds)
{
    if (!out_pixels) return ESP_ERR_INVALID_ARG;
    if (!s_initialised || !s_last_pixels) return ESP_ERR_INVALID_STATE;
    uint16_t count = (num_leds < s_config.num_leds) ? num_leds : s_config.num_leds;

    /* s_last_pixels is written by the render loop outside the mutex; the
     * mutex only orders this copy against state changes. A copy straddling
     * a frame boundary stays within the fade's endpoint frames. */
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(out_pixels, s_last_pixels, count * sizeof(rgbw_color_t));
    xSemaphoreGive(s_mutex);

    return ESP_OK;
}
#endif

bool effects_engine_is_raw_mode(void)
{
    if (!s_initialised) return false;
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool raw = (s_state.effect == EFFECT_RAW);
    xSemaphoreGive(s_mutex);
    return raw;
}
