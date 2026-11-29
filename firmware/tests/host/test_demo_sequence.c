// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Demo Sequence Unit Tests
 *
 * BUG-55:  Verify the RGBW wipe phase colors, demo_animation_start/stop,
 *          demo_task() ring stepping, and celebration wipe HSV math from
 *          demo_animation.c.
 * BUG-164: TC-VIS-09 — frame-accurate coverage of the first-boot celebration
 *          wipe. The REAL, shipped demo_animation_first_connect_wipe() is
 *          driven against a recording led_strip mock (LED_STRIP_MOCK_RECORD)
 *          with virtual time, and the exact op sequence it emits is asserted.
 *          No production code changed to make this testable.
 *
 * What this suite does NOT cover: whether the animation looks smooth or
 * impressive to a human eye — TC-VIS-09's actual wording. That needs a camera
 * and stays manual in firmware/tests/MANUAL_TEST_CASES.md.
 */

#include "unity.h"
#include <stdint.h>
#include <stdbool.h>

/* =========================================================================
 * Mocks & Stubs
 * ========================================================================= */

#define ESP_LOGI(tag, fmt, ...) ((void)0)
#define ESP_LOGW(tag, fmt, ...) ((void)0)
#define ESP_LOGE(tag, fmt, ...) ((void)0)

typedef void *TaskHandle_t;
typedef int BaseType_t;
#define pdPASS 1
#define pdFAIL 0

/* demo_animation_start() spawns demo_task(); the shim records it so a test
 * can run the real task body on its own thread of control (SH-22). */
static void (*s_spawned_task_fn)(void *) = NULL;
static void *s_spawned_task_arg = NULL;
static BaseType_t s_task_create_rc = pdPASS;

static BaseType_t xTaskCreate(void *func, const char *name, int stack,
                              void *param, int prio, void *handle)
{
    (void)name; (void)stack; (void)prio;
    if (s_task_create_rc != pdPASS) return s_task_create_rc;
    s_spawned_task_fn = (void (*)(void *))func;
    s_spawned_task_arg = param;
    if (handle) *(TaskHandle_t *)handle = (TaskHandle_t)0xD001;
    return pdPASS;
}
static void vTaskDelete(void *handle) { (void)handle; }

/* BUG-164: a 1 ms "tick" makes pdMS_TO_TICKS() the identity, so the recorder
 * sees the millisecond values the animation actually asks for. The device runs
 * at CONFIG_FREERTOS_HZ=100 (10 ms ticks), where each delay is rounded DOWN to
 * a whole tick — e.g. the 54 ms per-LED step becomes 50 ms, making the real
 * sequence ~2.4 s rather than the 2.564 s requested here. The on-device timing
 * assertion (CW-52) is windowed to accommodate that; this suite asserts intent. */
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) ((ms) / portTICK_PERIOD_MS)

#define LED_STRIP_MOCK_RECORD
#include "esp_err.h"
#include "mocks/led_strip.h"

/* demo_task() loops until its stop flag falls; the delay at the end of each
 * frame counts frames down and drops the flag when the budget runs out, the
 * way demo_animation_stop() does from another task. It sets the flag rather
 * than calling stop itself: stop waits for the task to exit (BUG-441), and
 * here the task is the caller. -1 = no budget (the wipe tests). */
static volatile bool s_running;
static int s_demo_frames_remaining = -1;

/* BUG-441: when set, the first delay outside the task body gives the spawned
 * task the CPU. That delay can only be demo_animation_stop()'s wait, so the
 * task runs to its exit, and its last LED writes land, inside that call. */
static bool s_run_task_during_stop_wait = false;
static bool s_task_body_ran = false;
static uint32_t s_stop_wait_ms = 0;
static bool s_in_task_body = false;

static void run_spawned_task(void)
{
    s_in_task_body = true;
    s_task_body_ran = true;
    s_spawned_task_fn(s_spawned_task_arg);
    s_in_task_body = false;
}

static void vTaskDelay(uint32_t ticks)
{
    led_mock_record_delay(ticks);
    if (!s_in_task_body) {
        s_stop_wait_ms += ticks;
        if (s_run_task_during_stop_wait && !s_task_body_ran) {
            run_spawned_task();
        }
        return;
    }
    if (s_demo_frames_remaining > 0) {
        s_demo_frames_remaining--;
        if (s_demo_frames_remaining == 0) {
            s_running = false;
        }
    }
}

/* Include the actual source file to access static structures/functions */
#include "demo_animation.c"

/* =========================================================================
 * BUG-164 Test Support — expected celebration wipe constants
 *
 * Mirrored from demo_animation.c deliberately: if someone edits the animation,
 * these must be updated too, and the ESPHome mirror re-checked
 * (test_celebration_esphome_consistency.py enforces the second half).
 * ========================================================================= */

#define WIPE_BRI            127     /* 50% brightness for the whole sequence */
#define WIPE_WARM_R         (WIPE_BRI / 4)
#define WIPE_WARM_W         WIPE_BRI
#define WIPE_PHASE1_MS      600
#define WIPE_PHASE1_PAUSE   100
#define WIPE_PHASE2_MS      500
#define WIPE_PHASE2_PAUSE   75
#define WIPE_BLACKOUT_MS    500
#define WIPE_FLASH_MS       800
#define WIPE_MIN_STEP_MS    10      /* per-LED delay floor for large rings */

/* A non-NULL opaque handle — the mock never dereferences it. */
static led_strip_handle_t fake_strip = (led_strip_handle_t)0xA1U;

static void run_wipe(uint16_t num_leds)
{
    led_mock_reset();
    s_demo_frames_remaining = -1;
    demo_animation_first_connect_wipe(fake_strip, num_leds);
    TEST_ASSERT_FALSE_MESSAGE(led_mock_overflowed(),
        "Recorder overflowed — the animation emitted far more ops than expected");
}

/** Run the real demo_animation_start() + demo_task() for `frames` frames. */
static void run_demo_frames(uint16_t num_leds, int frames)
{
    led_mock_reset();
    s_running = false;
    s_task = NULL;
    s_spawned_task_fn = NULL;
    s_spawned_task_arg = NULL;
    s_task_create_rc = pdPASS;
    s_demo_frames_remaining = frames;

    TEST_ASSERT_EQUAL(ESP_OK, demo_animation_start(fake_strip, num_leds));
    TEST_ASSERT_TRUE(s_running);
    TEST_ASSERT_NOT_NULL(s_spawned_task_fn);

    /* Calling demo_animation_start again while running is a no-op ESP_OK */
    TEST_ASSERT_EQUAL(ESP_OK, demo_animation_start(fake_strip, num_leds));

    /* Drive the real demo_task() until vTaskDelay drops its stop flag */
    run_spawned_task();
    TEST_ASSERT_FALSE(s_running);
    TEST_ASSERT_NULL(s_task);
}

/* Assert op i is a SET of the warm-white colour on the given LED index. */
static void assert_warm_white_set(int i, int expect_index)
{
    const led_mock_op_t *op = led_mock_op(i);
    TEST_ASSERT_NOT_NULL(op);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_SET, op->kind);
    TEST_ASSERT_EQUAL_INT(expect_index, op->index);
    TEST_ASSERT_EQUAL_UINT8(WIPE_WARM_R, op->r);
    TEST_ASSERT_EQUAL_UINT8(0, op->g);
    TEST_ASSERT_EQUAL_UINT8(0, op->b);
    TEST_ASSERT_EQUAL_UINT8(WIPE_WARM_W, op->w);
}

/* =========================================================================
 * Test Support
 * ========================================================================= */

void setUp(void)
{
    s_running = false;
    s_task = NULL;
    s_demo_frames_remaining = -1;
    s_task_create_rc = pdPASS;
    s_run_task_during_stop_wait = false;
    s_task_body_ran = false;
    s_stop_wait_ms = 0;
    s_in_task_body = false;
}

void tearDown(void)
{
    s_running = false;
    s_task = NULL;
    s_demo_frames_remaining = -1;
}

/* =========================================================================
 * BUG-55: Demo Animation Tests (exercising real demo_animation_start/demo_task)
 * ========================================================================= */

void test_phase_count_is_four(void)
{
    TEST_ASSERT_EQUAL(4, NUM_PHASES);
}

/* BUG-441: the demo task's closing clear used to land up to a frame (~80 ms)
 * into the celebration wipe, because stop only dropped a flag. The wipe starts
 * as soon as stop returns, so everything the task writes must precede that. */
void test_demo_stop_waits_for_the_task_to_exit(void)
{
    led_mock_reset();
    TEST_ASSERT_EQUAL(ESP_OK, demo_animation_start(fake_strip, 11));

    s_run_task_during_stop_wait = true;
    demo_animation_stop();

    TEST_ASSERT_TRUE_MESSAGE(s_task_body_ran,
                             "stop returned without letting the task run");
    TEST_ASSERT_FALSE(s_running);
    TEST_ASSERT_NULL(s_task);

    /* The task's closing clear + refresh are already in the log when stop
     * returns, and nothing the wipe would race with comes after them. */
    TEST_ASSERT_GREATER_OR_EQUAL(2, s_led_mock_count);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_REFRESH, led_mock_op(s_led_mock_count - 1)->kind);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_CLEAR, led_mock_op(s_led_mock_count - 2)->kind);
}

/* BUG-441: the first-boot path calls stop on every first connect, and on all
 * but the unprovisioned case no demo is running. That must cost nothing. */
void test_demo_stop_with_no_task_does_not_wait(void)
{
    led_mock_reset();
    demo_animation_stop();
    TEST_ASSERT_EQUAL_UINT32(0, s_stop_wait_ms);
    TEST_ASSERT_EQUAL_INT(0, s_led_mock_count);
}

/* BUG-441: stop runs on the system event task, so a demo task that never
 * exits must not hang it. And until that task is gone, a new start must not
 * put a second writer on the strip. */
void test_demo_stop_gives_up_on_a_stuck_task(void)
{
    led_mock_reset();
    TEST_ASSERT_EQUAL(ESP_OK, demo_animation_start(fake_strip, 11));
    s_spawned_task_fn = NULL;

    demo_animation_stop();

    TEST_ASSERT_FALSE(s_running);
    TEST_ASSERT_NOT_NULL(s_task);
    TEST_ASSERT_GREATER_THAN_UINT32(0, s_stop_wait_ms);
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(500, s_stop_wait_ms);

    TEST_ASSERT_NOT_EQUAL(ESP_OK, demo_animation_start(fake_strip, 11));
    TEST_ASSERT_NULL(s_spawned_task_fn);
    TEST_ASSERT_FALSE(s_running);
}

/* BUG-441: a failed start leaves nothing for stop to wait on. */
void test_demo_failed_start_leaves_nothing_running(void)
{
    led_mock_reset();
    s_task_create_rc = pdFAIL;
    TEST_ASSERT_EQUAL(ESP_FAIL, demo_animation_start(fake_strip, 11));
    TEST_ASSERT_FALSE(s_running);
    TEST_ASSERT_NULL(s_task);

    demo_animation_stop();
    TEST_ASSERT_EQUAL_UINT32(0, s_stop_wait_ms);
}

void test_phase_colors_rgbw(void)
{
    /* Phase 0: Red */
    TEST_ASSERT_EQUAL_UINT8(255, phases[0][0]);
    TEST_ASSERT_EQUAL_UINT8(0, phases[0][1]);
    TEST_ASSERT_EQUAL_UINT8(0, phases[0][2]);
    TEST_ASSERT_EQUAL_UINT8(0, phases[0][3]);
    
    /* Phase 1: Green */
    TEST_ASSERT_EQUAL_UINT8(0, phases[1][0]);
    TEST_ASSERT_EQUAL_UINT8(255, phases[1][1]);
    
    /* Phase 2: Blue */
    TEST_ASSERT_EQUAL_UINT8(255, phases[2][2]);
    
    /* Phase 3: White */
    TEST_ASSERT_EQUAL_UINT8(255, phases[3][3]);
}

void test_trail_led_wraps(void)
{
    /* Run 2 frames of the real demo_task() on a 24-LED ring:
     * Frame 0: active LED = 0 (Red 255), trail LED = 23 (Red 63)
     * Frame 1: active LED = 1 (Red 255), trail LED = 0  (Red 63) */
    run_demo_frames(24, 2);

    /* Each frame emits 5 ops: CLEAR, SET(pos), SET(trail), REFRESH, DELAY(80) */
    const led_mock_op_t *f0_active = led_mock_op(1);
    const led_mock_op_t *f0_trail  = led_mock_op(2);
    TEST_ASSERT_EQUAL_INT(0, f0_active->index);
    TEST_ASSERT_EQUAL_UINT8(255, f0_active->r);
    TEST_ASSERT_EQUAL_INT(23, f0_trail->index);
    TEST_ASSERT_EQUAL_UINT8(255 / 4, f0_trail->r);

    const led_mock_op_t *f1_active = led_mock_op(6);
    const led_mock_op_t *f1_trail  = led_mock_op(7);
    TEST_ASSERT_EQUAL_INT(1, f1_active->index);
    TEST_ASSERT_EQUAL_INT(0, f1_trail->index);
}

void test_position_advances_per_frame(void)
{
    /* Run 5 frames on a 4-LED ring through the real demo_task():
     * Frames 0..3 step pos 0..3 in phase 0 (Red); Frame 4 wraps to pos 0 in phase 1 (Green). */
    run_demo_frames(4, 5);

    for (int f = 0; f < 4; f++) {
        const led_mock_op_t *active = led_mock_op(f * 5 + 1);
        TEST_ASSERT_EQUAL_INT(f, active->index);
        TEST_ASSERT_EQUAL_UINT8(255, active->r);
        TEST_ASSERT_EQUAL_UINT8(0, active->g);
    }

    /* Frame 4 wrapped pos -> 0 and advanced phase -> 1 (Green) */
    const led_mock_op_t *f4_active = led_mock_op(4 * 5 + 1);
    TEST_ASSERT_EQUAL_INT(0, f4_active->index);
    TEST_ASSERT_EQUAL_UINT8(0, f4_active->r);
    TEST_ASSERT_EQUAL_UINT8(255, f4_active->g);
}

void test_phase_advances_after_full_ring(void)
{
    /* Run all 4 phases (4 * 4 = 16 frames) + 1 frame on a 4-LED ring through
     * the real demo_task() and verify phase wraps 0(R) -> 1(G) -> 2(B) -> 3(W) -> 0(R). */
    run_demo_frames(4, 17);

    /* Phase 0 (frame 0): Red */
    TEST_ASSERT_EQUAL_UINT8(255, led_mock_op(0 * 5 + 1)->r);
    /* Phase 1 (frame 4): Green */
    TEST_ASSERT_EQUAL_UINT8(255, led_mock_op(4 * 5 + 1)->g);
    /* Phase 2 (frame 8): Blue */
    TEST_ASSERT_EQUAL_UINT8(255, led_mock_op(8 * 5 + 1)->b);
    /* Phase 3 (frame 12): Warm White */
    TEST_ASSERT_EQUAL_UINT8(255, led_mock_op(12 * 5 + 1)->w);
    /* Wrapped back to Phase 0 (frame 16): Red at pos 0 */
    const led_mock_op_t *wrapped = led_mock_op(16 * 5 + 1);
    TEST_ASSERT_EQUAL_INT(0, wrapped->index);
    TEST_ASSERT_EQUAL_UINT8(255, wrapped->r);
    TEST_ASSERT_EQUAL_UINT8(0, wrapped->w);

    /* And when demo_animation_stop() terminated demo_task(), it cleared + refreshed the strip */
    TEST_ASSERT_EQUAL_INT(LED_MOCK_CLEAR, led_mock_op(17 * 5)->kind);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_REFRESH, led_mock_op(17 * 5 + 1)->kind);
}

void test_celebration_hsv_at_boundaries(void)
{
    uint8_t r, g, b;
    
    /* Hue 0 -> Red */
    hsv_to_rgb(0, 255, 255, &r, &g, &b);
    TEST_ASSERT_EQUAL_UINT8(255, r);
    TEST_ASSERT_EQUAL_UINT8(0, g);
    TEST_ASSERT_EQUAL_UINT8(0, b);
    
    /* Hue 120 -> Green */
    hsv_to_rgb(120, 255, 255, &r, &g, &b);
    TEST_ASSERT_EQUAL_UINT8(0, r);
    TEST_ASSERT_EQUAL_UINT8(255, g);
    TEST_ASSERT_EQUAL_UINT8(0, b);
    
    /* Hue 240 -> Blue */
    hsv_to_rgb(240, 255, 255, &r, &g, &b);
    TEST_ASSERT_EQUAL_UINT8(0, r);
    TEST_ASSERT_EQUAL_UINT8(0, g);
    TEST_ASSERT_EQUAL_UINT8(255, b);
}

/* =========================================================================
 * BUG-164: TC-VIS-09 — first-boot celebration wipe, frame by frame
 *
 * Sequence under test (11-LED ring, the shipped configuration):
 *   0.  clear + refresh                          — start from dark
 *   1.  LED 0..N warm white, refresh each, 54 ms — cumulative, 100 ms pause
 *   2.  LED 0..N rainbow,    refresh each, 45 ms — cumulative,  75 ms pause
 *   3.  clear + refresh                          — 500 ms blackout
 *   4.  all LEDs warm white, one refresh         — 800 ms flash, then clear
 * ========================================================================= */

#define RING 11  /* NUM_LEDS on the shipped board */

void test_wipe_starts_dark(void)
{
    /* TC-VIS-09: the wipe must begin from black, whatever the effects engine
     * left on the strip — otherwise the first frame shows the previous state. */
    run_wipe(RING);

    TEST_ASSERT_EQUAL_INT(LED_MOCK_CLEAR, led_mock_op(0)->kind);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_REFRESH, led_mock_op(1)->kind);
    /* Nothing is lit before that clear. */
    TEST_ASSERT_EQUAL_INT(2, led_mock_nth(LED_MOCK_SET, 0));
}

void test_wipe_phase1_warm_white_cumulative(void)
{
    /* TC-VIS-09: phase 1 walks warm white around the ring, leaving each LED
     * lit (cumulative wipe, not a single travelling dot). */
    run_wipe(RING);

    int op = 2;  /* after the opening clear + refresh */
    for (int i = 0; i < RING; i++) {
        assert_warm_white_set(op++, i);
        TEST_ASSERT_EQUAL_INT(LED_MOCK_REFRESH, led_mock_op(op++)->kind);
        const led_mock_op_t *d = led_mock_op(op++);
        TEST_ASSERT_EQUAL_INT(LED_MOCK_DELAY, d->kind);
        TEST_ASSERT_EQUAL_UINT32(WIPE_PHASE1_MS / RING, d->ms);
    }
    /* No clear anywhere inside the phase — that is what makes it cumulative. */
    const led_mock_op_t *pause = led_mock_op(op);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_DELAY, pause->kind);
    TEST_ASSERT_EQUAL_UINT32(WIPE_PHASE1_PAUSE, pause->ms);
}

void test_wipe_phase2_rainbow_hues(void)
{
    /* TC-VIS-09: phase 2 spreads a full 360 deg of hue evenly around the ring,
     * pure RGB with the white channel off. */
    run_wipe(RING);

    int op = 2 + (RING * 3) + 1;  /* phase 1 ops + its trailing pause */
    for (int i = 0; i < RING; i++) {
        uint16_t hue = (uint16_t)(i * 360 / RING);
        uint8_t er, eg, eb;
        hsv_to_rgb(hue, 255, WIPE_BRI, &er, &eg, &eb);

        const led_mock_op_t *set = led_mock_op(op++);
        TEST_ASSERT_EQUAL_INT(LED_MOCK_SET, set->kind);
        TEST_ASSERT_EQUAL_INT(i, set->index);
        TEST_ASSERT_EQUAL_UINT8(er, set->r);
        TEST_ASSERT_EQUAL_UINT8(eg, set->g);
        TEST_ASSERT_EQUAL_UINT8(eb, set->b);
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, set->w,
            "Rainbow phase must not drive the white channel");

        TEST_ASSERT_EQUAL_INT(LED_MOCK_REFRESH, led_mock_op(op++)->kind);
        const led_mock_op_t *d = led_mock_op(op++);
        TEST_ASSERT_EQUAL_INT(LED_MOCK_DELAY, d->kind);
        TEST_ASSERT_EQUAL_UINT32(WIPE_PHASE2_MS / RING, d->ms);
    }

    const led_mock_op_t *pause = led_mock_op(op);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_DELAY, pause->kind);
    TEST_ASSERT_EQUAL_UINT32(WIPE_PHASE2_PAUSE, pause->ms);
}

void test_wipe_hues_span_the_ring(void)
{
    /* Guard against a regression that collapses the hue spread (e.g. an
     * integer-division slip making every LED hue 0): the ring must show a
     * strictly increasing hue series covering most of the colour wheel. */
    uint16_t prev = 0;
    for (int i = 1; i < RING; i++) {
        uint16_t hue = (uint16_t)(i * 360 / RING);
        TEST_ASSERT_GREATER_THAN_UINT16(prev, hue);
        prev = hue;
    }
    TEST_ASSERT_GREATER_THAN_UINT16(300, prev);  /* last LED is deep in magenta */
}

void test_wipe_phase3_blackout(void)
{
    /* TC-VIS-09: a clean 500 ms blackout separates the wipes from the flash. */
    run_wipe(RING);

    int op = 2 + (RING * 3) + 1 + (RING * 3) + 1;
    TEST_ASSERT_EQUAL_INT(LED_MOCK_CLEAR, led_mock_op(op++)->kind);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_REFRESH, led_mock_op(op++)->kind);
    const led_mock_op_t *d = led_mock_op(op);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_DELAY, d->kind);
    TEST_ASSERT_EQUAL_UINT32(WIPE_BLACKOUT_MS, d->ms);
}

void test_wipe_phase4_flash_then_off(void)
{
    /* TC-VIS-09: the finale lights the whole ring warm white in ONE refresh
     * (a simultaneous flash, not another wipe), holds, then goes dark. */
    run_wipe(RING);

    int op = 2 + (RING * 3) + 1 + (RING * 3) + 1 + 3;
    for (int i = 0; i < RING; i++) {
        assert_warm_white_set(op++, i);
    }
    TEST_ASSERT_EQUAL_INT(LED_MOCK_REFRESH, led_mock_op(op++)->kind);

    const led_mock_op_t *d = led_mock_op(op++);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_DELAY, d->kind);
    TEST_ASSERT_EQUAL_UINT32(WIPE_FLASH_MS, d->ms);

    /* Ends dark, and that is the last thing it does. */
    TEST_ASSERT_EQUAL_INT(LED_MOCK_CLEAR, led_mock_op(op++)->kind);
    TEST_ASSERT_EQUAL_INT(LED_MOCK_REFRESH, led_mock_op(op++)->kind);
    TEST_ASSERT_EQUAL_INT_MESSAGE(op, led_mock_count(),
        "Celebration wipe emitted ops after its final clear");
}

void test_wipe_total_duration(void)
{
    /* The whole celebration is ~2.5 s of requested delay. A change here is a
     * change to the user-visible first-boot moment, so it must be deliberate. */
    run_wipe(RING);

    uint32_t expected = (uint32_t)(WIPE_PHASE1_MS / RING) * RING + WIPE_PHASE1_PAUSE
                      + (uint32_t)(WIPE_PHASE2_MS / RING) * RING + WIPE_PHASE2_PAUSE
                      + WIPE_BLACKOUT_MS + WIPE_FLASH_MS;
    TEST_ASSERT_EQUAL_UINT32(2564, expected);   /* the arithmetic, spelled out */
    TEST_ASSERT_EQUAL_UINT32(expected, led_mock_elapsed());
}

void test_wipe_brightness_capped_at_50_percent(void)
{
    /* REQ: the celebration runs at 50% so a first boot in a dark room is not
     * blinding. No channel of any emitted pixel may exceed BRI. */
    run_wipe(RING);

    for (int i = 0; i < led_mock_count(); i++) {
        const led_mock_op_t *op = led_mock_op(i);
        if (op->kind != LED_MOCK_SET) continue;
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(WIPE_BRI, op->r);
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(WIPE_BRI, op->g);
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(WIPE_BRI, op->b);
        TEST_ASSERT_LESS_OR_EQUAL_UINT8(WIPE_BRI, op->w);
    }
}

void test_wipe_large_ring_clamps_step_delay(void)
{
    /* On a ring long enough that 600/N rounds below the floor, the per-LED
     * delay clamps at 10 ms rather than collapsing to 0 (which would make the
     * wipe an instantaneous flash). */
    const uint16_t big = 64;
    run_wipe(big);

    const led_mock_op_t *first_delay = led_mock_op(led_mock_nth(LED_MOCK_DELAY, 0));
    TEST_ASSERT_NOT_NULL(first_delay);
    TEST_ASSERT_EQUAL_UINT32(WIPE_MIN_STEP_MS, first_delay->ms);
    /* Unclamped the step would be 600/64 = 9 ms, under the floor. */
    TEST_ASSERT_LESS_THAN_UINT32(WIPE_MIN_STEP_MS, WIPE_PHASE1_MS / big);
}

void test_wipe_rejects_null_strip(void)
{
    /* A NULL handle or an empty ring must return without touching the driver —
     * the wipe runs on a boot path where the strip may not be initialised. */
    led_mock_reset();
    demo_animation_first_connect_wipe(NULL, RING);
    TEST_ASSERT_EQUAL_INT(0, led_mock_count());

    led_mock_reset();
    demo_animation_first_connect_wipe(fake_strip, 0);
    TEST_ASSERT_EQUAL_INT(0, led_mock_count());
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_phase_count_is_four);
    RUN_TEST(test_phase_colors_rgbw);
    RUN_TEST(test_trail_led_wraps);
    RUN_TEST(test_position_advances_per_frame);
    RUN_TEST(test_phase_advances_after_full_ring);
    RUN_TEST(test_celebration_hsv_at_boundaries);
    /* BUG-164 — TC-VIS-09 */
    RUN_TEST(test_wipe_starts_dark);
    RUN_TEST(test_wipe_phase1_warm_white_cumulative);
    RUN_TEST(test_wipe_phase2_rainbow_hues);
    RUN_TEST(test_wipe_hues_span_the_ring);
    RUN_TEST(test_wipe_phase3_blackout);
    RUN_TEST(test_wipe_phase4_flash_then_off);
    RUN_TEST(test_wipe_total_duration);
    RUN_TEST(test_wipe_brightness_capped_at_50_percent);
    RUN_TEST(test_wipe_large_ring_clamps_step_delay);
    RUN_TEST(test_wipe_rejects_null_strip);
    RUN_TEST(test_demo_stop_waits_for_the_task_to_exit);
    RUN_TEST(test_demo_stop_with_no_task_does_not_wait);
    RUN_TEST(test_demo_stop_gives_up_on_a_stuck_task);
    RUN_TEST(test_demo_failed_start_leaves_nothing_running);
    return UNITY_END();
}
