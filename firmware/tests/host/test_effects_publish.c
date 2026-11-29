// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Effects Engine Frame Publication Tests
 *
 * Regression coverage for the render/reader race in effects_engine.c.
 *
 * The render loop used to build each frame directly in s_pixels — memset,
 * then the effect function, then the notification overlay — all without
 * holding s_mutex. effects_engine_get_rendered_pixels() and the cross-fade
 * snapshot in effects_engine_set_state_with_transition() both read s_pixels
 * *under* the mutex, so the mutex ordered them against state changes but not
 * against the render loop's own writes. A reader that landed mid-render got a
 * frame that was never displayed: some pixels from the frame being built, the
 * rest left over from the one before.
 *
 * Visible through GET/POST /api/pixels on both the HTTP and USB Serial
 * transports, and — the part that is not merely cosmetic — through the
 * cross-fade, which seeded its "from" snapshot with that same torn buffer.
 *
 * The fix builds each frame in a private scratch buffer (s_frame) and
 * publishes it into s_pixels in one memcpy under the mutex, so a reader sees
 * either the whole previous frame or the whole new one.
 *
 * HOW THIS TESTS A RACE WITHOUT THREADS
 * The notification overlay hook runs inside the render loop at exactly the
 * moment of interest: after the effect has written the frame buffer, before
 * the frame is published. It is a weak symbol, so this suite defines its own
 * and uses it as a deterministic "a reader ran here" seam — no scheduler, no
 * sleeps, no flakiness. Against the pre-fix engine these tests fail; against
 * the fixed one they pass.
 *
 * The engine's while(1) render task cannot be called from a test, so the loop
 * body is factored into render_frame() and stepped one frame at a time here.
 */

#include "unity.h"
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* =========================================================================
 * Shims — the mock freertos/FreeRTOS.h and freertos/task.h are deliberately
 * empty, so the task-side surface the engine needs is defined here. The
 * render task is never started: xTaskCreate is a no-op that reports success,
 * and this suite drives render_frame() directly instead.
 * ========================================================================= */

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

static uint32_t s_mock_ticks = 0;
static uint32_t xTaskGetTickCount(void) { return s_mock_ticks; }

#define LAMP_NUM_LEDS_TEST 11

/* Forward declaration so the hook below can call into the engine. The real
 * prototype arrives with effects_engine.h via effects_engine.c. */
#include "rgbw_types.h"

/* ---- Observation seam: what a concurrent reader sees mid-render ---- */
static bool         s_hook_enabled       = false;
static bool         s_hook_write_overlay = false;
static bool         s_hook_start_fade    = false;
static bool         s_hook_ran           = false;
static rgbw_color_t s_hook_observed[LAMP_NUM_LEDS_TEST];

/* The engine calls this after the effect has filled the frame buffer and
 * before the frame is published — i.e. from inside the window the race lived
 * in. Declared (weak) by effects_engine.c; defined here so the engine's
 * NULL-check finds it and the hook actually runs. */
bool notification_manager_render(rgbw_color_t *pixels, uint16_t num_leds,
                                 uint32_t frame);

/* thermal_manager is likewise a weak hook the shipped firmware provides.
 * Both hooks are only DECLARED before the engine is included and defined
 * after it: the engine's own weak declaration has to be the first one the
 * compiler sees, or it warns that the attribute follows the definition and
 * that its NULL-check can never fail. */
float thermal_manager_get_cap(void);

/* Pull in the real engine. SHARED_DIR/src is on the include path, and
 * including the .c gives the test access to render_frame() and the module
 * statics — the same approach test_demo_sequence.c and test_event_log_ring.c
 * use to exercise shipped code unmodified. */
#include "effects_engine.c"

static led_strip_handle_t s_fake_strip = (led_strip_handle_t)0xA1u;

float thermal_manager_get_cap(void) { return 1.0f; }

bool notification_manager_render(rgbw_color_t *pixels, uint16_t num_leds,
                                 uint32_t frame)
{
    (void)frame;
    if (!s_hook_enabled) return false;
    s_hook_ran = true;

    if (s_hook_write_overlay) {
        /* A half-applied overlay: pixel 0 only. Under the old code this was
         * immediately visible to a reader, producing a frame that mixed the
         * overlay, the new effect output and nothing else — a frame the strip
         * never showed. */
        pixels[0] = (rgbw_color_t){ .r = 0xEE, .g = 0, .b = 0, .w = 0 };
    }

    if (s_hook_start_fade) {
        /* A transition requested mid-render snapshots s_pixels for its
         * cross-fade "from" endpoint. It must snapshot a real frame. */
        effects_state_t st;
        effects_engine_get_state(&st);
        st.brightness = 128;
        effects_engine_set_state_with_transition(&st, 300);
    }

    /* What would GET /api/pixels return if it landed right here? */
    effects_engine_get_rendered_pixels(s_hook_observed, num_leds);

    return s_hook_write_overlay;
}

/* =========================================================================
 * Helpers
 * ========================================================================= */

static void reset_hook(void)
{
    s_hook_enabled       = false;
    s_hook_write_overlay = false;
    s_hook_start_fade    = false;
    s_hook_ran           = false;
    memset(s_hook_observed, 0, sizeof(s_hook_observed));
}

/** Put the engine in raw mode with every LED set to a uniform red level.
 *  Raw mode gives each frame a known, deliberately chosen content, so a torn
 *  read is unambiguous: every pixel of a complete frame carries the same
 *  value, and any mixture stands out. */
static void set_raw_uniform(uint8_t r)
{
    rgbw_color_t px[LAMP_NUM_LEDS_TEST];
    for (int i = 0; i < LAMP_NUM_LEDS_TEST; i++) {
        px[i] = (rgbw_color_t){ .r = r, .g = 0, .b = 0, .w = 0 };
    }
    TEST_ASSERT_EQUAL(ESP_OK,
        effects_engine_set_raw_pixels(px, LAMP_NUM_LEDS_TEST));
}

static void lamp_on_full(void)
{
    effects_state_t st;
    effects_engine_get_state(&st);
    st.on         = true;
    st.brightness = 255;
    st.ww_boost   = WW_BOOST_OFF;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state(&st));
}

static void assert_all_r(const rgbw_color_t *px, uint8_t expect,
                         const char *what)
{
    for (int i = 0; i < LAMP_NUM_LEDS_TEST; i++) {
        char msg[128];
        snprintf(msg, sizeof(msg),
                 "%s: pixel %d r=%u, expected %u (a mixed frame means a "
                 "reader saw a partially-rendered buffer)",
                 what, i, (unsigned)px[i].r, (unsigned)expect);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(expect, px[i].r, msg);
    }
}

static rgbw_color_t g_read[LAMP_NUM_LEDS_TEST];
static void read_published(void)
{
    TEST_ASSERT_EQUAL(ESP_OK,
        effects_engine_get_rendered_pixels(g_read, LAMP_NUM_LEDS_TEST));
}

/** Render one frame with the hook disabled, leaving `r` published. */
static void publish_uniform_frame(uint32_t *frame, uint8_t r)
{
    reset_hook();
    set_raw_uniform(r);
    render_frame(frame);
    read_published();
    assert_all_r(g_read, r, "setup frame");
}

void setUp(void)
{
    reset_hook();
    lamp_on_full();
}

void tearDown(void) { reset_hook(); }

/* =========================================================================
 * Tests
 * ========================================================================= */

/**
 * A read taken mid-render returns the previous complete frame.
 *
 * Pre-fix, the effect had already written the new frame straight into
 * s_pixels by the time the hook ran, so this read returned the in-flight
 * frame instead — the getter's contract ("the current rendered output") was
 * satisfied by a buffer the render loop was still writing.
 */
void test_mid_render_read_returns_previous_complete_frame(void)
{
    uint32_t frame = 0;
    publish_uniform_frame(&frame, 0x0A);

    set_raw_uniform(0xB0);
    s_hook_enabled = true;
    render_frame(&frame);

    TEST_ASSERT_TRUE_MESSAGE(s_hook_ran,
        "the notification hook never ran — the mid-render seam is not wired");
    assert_all_r(s_hook_observed, 0x0A, "mid-render read");

    /* Once the frame is published, the new content is what readers get. */
    read_published();
    assert_all_r(g_read, 0xB0, "published frame");
}

/**
 * A half-applied overlay is never observable.
 *
 * This is the reported symptom in its exact shape: pixel 0 from the frame
 * being built, pixels 1..10 from somewhere else. Pre-fix a reader saw
 * [0xEE, 0xB0 x10]; that frame was never displayed and never should have been
 * readable.
 */
void test_mid_render_read_is_never_a_mixture_of_two_frames(void)
{
    uint32_t frame = 0;
    publish_uniform_frame(&frame, 0x0A);

    set_raw_uniform(0xB0);
    s_hook_enabled       = true;
    s_hook_write_overlay = true;
    render_frame(&frame);

    TEST_ASSERT_TRUE(s_hook_ran);
    assert_all_r(s_hook_observed, 0x0A, "mid-render read during overlay");

    /* The overlay itself is not lost — it lands in the published frame, all
     * at once, alongside the effect output it was drawn over. */
    read_published();
    TEST_ASSERT_EQUAL_UINT8(0xEE, g_read[0].r);
    for (int i = 1; i < LAMP_NUM_LEDS_TEST; i++) {
        TEST_ASSERT_EQUAL_UINT8(0xB0, g_read[i].r);
    }
}

/**
 * The cross-fade "from" endpoint is a frame that really was displayed.
 *
 * effects_engine_set_state_with_transition() snapshots s_pixels to seed the
 * blend. Seeded from a torn buffer, the fade starts from a frame that never
 * existed — a visible glitch rather than a wrong diagnostic reading, which is
 * why this half of the bug mattered beyond /api/pixels.
 */
void test_transition_snapshot_taken_mid_render_uses_a_complete_frame(void)
{
    uint32_t frame = 0;
    publish_uniform_frame(&frame, 0x0A);

    set_raw_uniform(0xB0);
    s_hook_enabled       = true;
    s_hook_write_overlay = true;
    s_hook_start_fade    = true;
    render_frame(&frame);

    TEST_ASSERT_TRUE(s_hook_ran);
    TEST_ASSERT_TRUE_MESSAGE(s_trans_frames_rem > 0,
        "no transition is in flight — the fade was never started");

    /* Brightness was 255 and ww_boost off when the snapshot was taken, so the
     * stored linear values are the frame's own values, unscaled. */
    for (int i = 0; i < LAMP_NUM_LEDS_TEST; i++) {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0x0A, s_trans_from[i].r,
            "cross-fade seeded from a frame that was never displayed");
    }
}

/**
 * The published buffer still tracks the effect output frame by frame — the
 * fix must not make readings stale beyond the one frame the contract allows.
 */
void test_each_frame_is_published_in_turn(void)
{
    uint32_t frame = 0;
    const uint8_t seq[] = { 0x11, 0x22, 0x33, 0x44, 0x55 };

    for (unsigned i = 0; i < sizeof(seq) / sizeof(seq[0]); i++) {
        reset_hook();
        set_raw_uniform(seq[i]);
        render_frame(&frame);
        read_published();
        assert_all_r(g_read, seq[i], "sequential publish");
    }
}

/**
 * The scratch buffer and the published buffer are genuinely distinct storage.
 * If a refactor ever aliased them the tests above would still pass whenever
 * the timing happened to be benign, so assert the separation directly.
 */
void test_render_scratch_and_published_buffers_are_distinct(void)
{
    TEST_ASSERT_NOT_NULL(s_pixels);
    TEST_ASSERT_NOT_NULL(s_frame);
    TEST_ASSERT_TRUE_MESSAGE(s_pixels != s_frame,
        "s_pixels and s_frame alias — readers can see a partial frame again");
}

/* =========================================================================
 * BUG-316 — the raw buffer accessor
 *
 * POST /api/pixels used to answer from the rendered buffer, which the render
 * task refills from the raw buffer only on its next tick, so every POST echoed
 * the frame before the one it had just written. The handler now answers from
 * effects_engine_get_raw_pixels(), whose contract is: exactly what the raw
 * setters last wrote, regardless of whether a frame has rendered since.
 * ========================================================================= */

static rgbw_color_t g_raw[LAMP_NUM_LEDS_TEST];
static void read_raw(void)
{
    TEST_ASSERT_EQUAL(ESP_OK,
        effects_engine_get_raw_pixels(g_raw, LAMP_NUM_LEDS_TEST));
}

static rgbw_color_t px_of(uint8_t i)
{
    return (rgbw_color_t){ .r = i, .g = (uint8_t)(i + 0x40),
                           .b = (uint8_t)(i + 0x80), .w = (uint8_t)(i + 0xC0) };
}

static void assert_px_equal(rgbw_color_t expect, rgbw_color_t got, int i,
                            const char *what)
{
    char msg[96];
    snprintf(msg, sizeof(msg), "%s: pixel %d", what, i);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(expect.r, got.r, msg);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(expect.g, got.g, msg);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(expect.b, got.b, msg);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(expect.w, got.w, msg);
}

/** A full raw write reads back through the raw getter at once — before any
 *  frame has rendered — while the rendered getter still holds the previous
 *  frame. The second half is the exact stale reply BUG-316 reported. */
void test_raw_getter_returns_the_frame_just_written(void)
{
    uint32_t frame = 0;
    publish_uniform_frame(&frame, 0x0A);

    rgbw_color_t want[LAMP_NUM_LEDS_TEST];
    for (int i = 0; i < LAMP_NUM_LEDS_TEST; i++) want[i] = px_of((uint8_t)i);
    TEST_ASSERT_EQUAL(ESP_OK,
        effects_engine_set_raw_pixels(want, LAMP_NUM_LEDS_TEST));

    read_raw();
    for (int i = 0; i < LAMP_NUM_LEDS_TEST; i++) {
        assert_px_equal(want[i], g_raw[i], i, "raw getter after full write");
    }

    /* No render tick has run: the rendered buffer is still the old frame. */
    read_published();
    assert_all_r(g_read, 0x0A, "rendered getter before the next tick");
}

/** A sequential partial write replaces entries 0..N-1 only; the rest of the
 *  raw buffer is what the previous write left there. */
void test_raw_getter_after_partial_write_keeps_the_remainder(void)
{
    rgbw_color_t prev[LAMP_NUM_LEDS_TEST];
    for (int i = 0; i < LAMP_NUM_LEDS_TEST; i++) prev[i] = px_of((uint8_t)(0x20 + i));
    TEST_ASSERT_EQUAL(ESP_OK,
        effects_engine_set_raw_pixels(prev, LAMP_NUM_LEDS_TEST));

    rgbw_color_t head[3];
    for (int i = 0; i < 3; i++) head[i] = px_of((uint8_t)(0x90 + i));
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_raw_pixels(head, 3));

    read_raw();
    for (int i = 0; i < 3; i++) {
        assert_px_equal(head[i], g_raw[i], i, "posted entries");
    }
    for (int i = 3; i < LAMP_NUM_LEDS_TEST; i++) {
        assert_px_equal(prev[i], g_raw[i], i, "untouched remainder");
    }
}

/** A single sparse write reads back at its index and nowhere else. */
void test_raw_getter_after_single_pixel_write(void)
{
    rgbw_color_t prev[LAMP_NUM_LEDS_TEST];
    for (int i = 0; i < LAMP_NUM_LEDS_TEST; i++) prev[i] = px_of((uint8_t)(0x30 + i));
    TEST_ASSERT_EQUAL(ESP_OK,
        effects_engine_set_raw_pixels(prev, LAMP_NUM_LEDS_TEST));

    rgbw_color_t c = { .r = 1, .g = 2, .b = 3, .w = 4 };
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_raw_pixel(5, c));

    read_raw();
    for (int i = 0; i < LAMP_NUM_LEDS_TEST; i++) {
        assert_px_equal(i == 5 ? c : prev[i], g_raw[i], i, "single pixel write");
    }
}

/** Argument checks match the rendered getter: a NULL buffer is rejected, and
 *  a buffer larger than the strip receives only num_leds entries. */
void test_raw_getter_rejects_bad_args_and_clamps_count(void)
{
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
        effects_engine_get_raw_pixels(NULL, LAMP_NUM_LEDS_TEST));

    rgbw_color_t big[LAMP_NUM_LEDS_TEST + 4];
    memset(big, 0xEE, sizeof(big));
    TEST_ASSERT_EQUAL(ESP_OK,
        effects_engine_get_raw_pixels(big, LAMP_NUM_LEDS_TEST + 4));
    for (int i = LAMP_NUM_LEDS_TEST; i < LAMP_NUM_LEDS_TEST + 4; i++) {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0xEE, big[i].r,
            "raw getter wrote past the strip's LED count");
    }
}

/* =========================================================================
 * BUG-334: a brightness-only fade survives raw pixel writes
 *
 * A transition that starts and ends in EFFECT_RAW is a level fade: it
 * interpolates brightness and applies it to whatever raw frame is current.
 * Before the fix every raw write set s_trans_frames_rem = 0, so a host
 * streaming frames snapped to the fade's target on its next frame.
 * ========================================================================= */

/** Output (post-gamma) red channel of pixel 0 — what the strip was sent. */
static uint8_t out_r(void) { return s_last_pixels[0].r; }

/** Raw mode, uniform `r`, lamp on at `bri`, one frame rendered. */
static void raw_steady(uint32_t *frame, uint8_t r, uint8_t bri)
{
    reset_hook();
    set_raw_uniform(r);
    effects_state_t st;
    effects_engine_get_state(&st);
    st.on = true;
    st.brightness = bri;
    st.ww_boost = WW_BOOST_OFF;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state(&st));
    render_frame(frame);
}

static void start_fade(bool on, uint8_t bri, uint16_t ms)
{
    effects_state_t st;
    effects_engine_get_state(&st);
    st.on = on;
    st.brightness = bri;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state_with_transition(&st, ms));
}

void test_raw_write_does_not_cancel_a_brightness_fade(void)
{
    uint32_t frame = 0;
    raw_steady(&frame, 200, 255);

    start_fade(true, 0, 1000);            /* 30 frames */
    for (int i = 0; i < 5; i++) render_frame(&frame);

    set_raw_uniform(100);                 /* the host's next frame */
    TEST_ASSERT_GREATER_THAN_UINT16_MESSAGE(0, s_trans_frames_rem,
        "a raw write cancelled a brightness-only fade");

    render_frame(&frame);
    /* The NEW frame, dimmed by the fade: lit, but below 100 at full level. */
    TEST_ASSERT_GREATER_THAN_UINT8(0, out_r());
    TEST_ASSERT_LESS_THAN_UINT8(s_gamma8[100], out_r());
}

void test_brightness_fade_follows_live_frames_down_to_black(void)
{
    uint32_t frame = 0;
    raw_steady(&frame, 255, 255);
    start_fade(true, 0, 1000);

    uint8_t prev = 255;
    int frames = 0;
    while (s_trans_frames_rem > 0) {
        /* Alternate content every frame, as a live show would. The level
         * term must still fall monotonically on the frames with r=255. */
        bool full = (frames % 2) == 0;
        set_raw_uniform(full ? 255 : 128);
        render_frame(&frame);
        if (full) {
            TEST_ASSERT_LESS_OR_EQUAL_UINT8(prev, out_r());
            prev = out_r();
        }
        TEST_ASSERT_LESS_THAN_MESSAGE(40, ++frames,
            "fade never finished — raw writes kept it alive or restarted it");
    }
    render_frame(&frame);
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, out_r(), "fade did not reach black");
}

void test_fade_off_in_raw_mode_shows_the_live_frame(void)
{
    uint32_t frame = 0;
    raw_steady(&frame, 10, 255);
    start_fade(false, 255, 1000);         /* on -> off */
    render_frame(&frame);

    /* A frame arriving mid-fade is what fades out, not the old snapshot. */
    set_raw_uniform(250);
    render_frame(&frame);
    TEST_ASSERT_GREATER_THAN_UINT8_MESSAGE(s_gamma8[10], out_r(),
        "fade-off kept showing the snapshot instead of the live frame");
}

void test_replacing_a_level_fade_starts_from_the_current_level(void)
{
    uint32_t frame = 0;
    raw_steady(&frame, 255, 255);
    start_fade(true, 0, 1000);
    for (int i = 0; i < 15; i++) render_frame(&frame);   /* about halfway */
    uint8_t mid = out_r();
    TEST_ASSERT_GREATER_THAN_UINT8(0, mid);
    TEST_ASSERT_LESS_THAN_UINT8(255, mid);

    start_fade(true, 255, 1000);          /* reverse direction */
    render_frame(&frame);
    /* First frame of the new fade sits at the old fade's level, not at 0
     * (the old target) and not at 255. */
    TEST_ASSERT_UINT8_WITHIN_MESSAGE(12, mid, out_r(),
        "reversing a fade mid-way jumped instead of continuing");
}

void test_raw_write_still_cancels_a_fade_between_effects(void)
{
    uint32_t frame = 0;
    effects_state_t st;
    effects_engine_get_state(&st);
    st.on = true;
    st.brightness = 255;
    st.effect = EFFECT_SOLID;
    st.color1 = (rgbw_color_t){ .r = 255 };
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state(&st));
    render_frame(&frame);

    st.brightness = 64;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state_with_transition(&st, 1000));
    render_frame(&frame);
    TEST_ASSERT_GREATER_THAN_UINT16(0, s_trans_frames_rem);

    set_raw_uniform(100);                 /* leaving Solid for raw */
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(0, s_trans_frames_rem,
        "a cross-fade between effects must still be cancelled by a raw write");
}

void test_notification_renders_when_lamp_is_off_and_clears_on_expiry(void)
{
    uint32_t frame = 0;
    effects_state_t st;
    effects_engine_get_state(&st);
    st.on = false;
    st.brightness = 50;
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_set_state(&st));
    render_frame(&frame);
    TEST_ASSERT_EQUAL_UINT8(0, out_r());

    /* Active notification while lamp is off must render at full overlay level
     * (not suppressed by state.on == false or double-scaled by state.brightness). */
    s_hook_enabled = true;
    s_hook_write_overlay = true;
    render_frame(&frame);
    TEST_ASSERT_TRUE(s_hook_ran);
    TEST_ASSERT_EQUAL_UINT8(s_gamma8[0xEE], out_r());

    /* The OTA transfer cap still bounds a notification (the thermal cap goes
     * through the same fx_effective_brightness() call). */
    effects_engine_set_transfer_cap(0.2f);
    render_frame(&frame);
    TEST_ASSERT_EQUAL_UINT8(
        s_gamma8[fx_scale8(0xEE, fx_effective_brightness(255, 1.0f, 0.2f))],
        out_r());
    effects_engine_set_transfer_cap(1.0f);

    /* When notification ends and lamp is still off, strip must clear back to 0. */
    reset_hook();
    render_frame(&frame);
    TEST_ASSERT_EQUAL_UINT8(0, out_r());
    read_published();
    TEST_ASSERT_EQUAL_UINT8(0, g_read[0].r);
}

void test_nvs_save_debounce_survives_tick_wrap(void)
{
    /* SH-12: a deadline set just before the 32-bit tick counter wraps must
     * still fall due just after it. The old check (`now > deadline`) read
     * 0x00000010 as earlier than 0xFFFFFFF0 and held the save ~49 days. */
    TEST_ASSERT_TRUE(nvs_save_due(true, 0x00000010u, 0xFFFFFFF0u));
    TEST_ASSERT_FALSE(nvs_save_due(true, 0xFFFFFF00u, 0xFFFFFFF0u));
    TEST_ASSERT_TRUE(nvs_save_due(true, 0xFFFFFFF0u, 0xFFFFFFF0u));

    /* A deadline that wrapped to 0 is a real deadline, not "nothing pending"
     * (the old sentinel), and nothing is due without a pending change. */
    TEST_ASSERT_TRUE(nvs_save_due(true, 5u, 0u));
    TEST_ASSERT_FALSE(nvs_save_due(false, 0x00000010u, 0xFFFFFFF0u));
}

int main(void)
{
    effects_engine_config_t cfg = {
        .led_strip  = s_fake_strip,
        .num_leds   = LAMP_NUM_LEDS_TEST,
        .boot_power = LAMP_BOOT_POWER_RESTORE,
    };
    TEST_ASSERT_EQUAL(ESP_OK, effects_engine_init(&cfg));

    UNITY_BEGIN();
    RUN_TEST(test_mid_render_read_returns_previous_complete_frame);
    RUN_TEST(test_mid_render_read_is_never_a_mixture_of_two_frames);
    RUN_TEST(test_transition_snapshot_taken_mid_render_uses_a_complete_frame);
    RUN_TEST(test_each_frame_is_published_in_turn);
    RUN_TEST(test_render_scratch_and_published_buffers_are_distinct);
    RUN_TEST(test_raw_getter_returns_the_frame_just_written);
    RUN_TEST(test_raw_getter_after_partial_write_keeps_the_remainder);
    RUN_TEST(test_raw_getter_after_single_pixel_write);
    RUN_TEST(test_raw_getter_rejects_bad_args_and_clamps_count);
    RUN_TEST(test_raw_write_does_not_cancel_a_brightness_fade);
    RUN_TEST(test_brightness_fade_follows_live_frames_down_to_black);
    RUN_TEST(test_fade_off_in_raw_mode_shows_the_live_frame);
    RUN_TEST(test_replacing_a_level_fade_starts_from_the_current_level);
    RUN_TEST(test_raw_write_still_cancels_a_fade_between_effects);
    RUN_TEST(test_notification_renders_when_lamp_is_off_and_clears_on_expiry);
    RUN_TEST(test_nvs_save_debounce_survives_tick_wrap);
    return UNITY_END();
}
