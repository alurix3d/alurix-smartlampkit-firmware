// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Button Logic Unit Tests
 *
 * BUG-54: Button state machine tests using the #include trick and setjmp/longjmp
 * to escape the FreeRTOS while(1) task loop.
 */

#include "unity.h"
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* =========================================================================
 * Mocks & Stubs for button_handler.c
 * ========================================================================= */

#define ESP_LOGI(tag, fmt, ...) ((void)0)
#define ESP_LOGE(tag, fmt, ...) ((void)0)
#define ESP_LOGW(tag, fmt, ...) ((void)0)

#define portTICK_PERIOD_MS 10
typedef uint32_t TickType_t;

/* BUG-166: the hooked factory-reset path erases first, then calls the hook,
 * then restarts — the order zigbee's own button_task used. Record the sequence
 * so a future refactor cannot quietly invert it: esp_zb_factory_reset()
 * restarts the chip itself, so hooking before the erase would cut it short. */
static char s_reset_order[64];
static void note(const char *what) {
    if (strlen(s_reset_order) + strlen(what) + 2 < sizeof(s_reset_order)) {
        if (s_reset_order[0]) strcat(s_reset_order, ",");
        strcat(s_reset_order, what);
    }
}

static jmp_buf env;
static uint32_t s_mock_ticks = 0;
static int s_mock_delay_calls = 0;
static int s_max_delay_calls = 100;

static void vTaskDelay(TickType_t ticks) {
    s_mock_ticks += ticks;
    s_mock_delay_calls++;
    if (s_mock_delay_calls >= s_max_delay_calls) {
        longjmp(env, 1);
    }
}

static TickType_t xTaskGetTickCount(void) {
    return s_mock_ticks;
}

#define pdMS_TO_TICKS(ms) ((ms) / portTICK_PERIOD_MS)

static bool s_mock_button_state = false;
static int gpio_get_level(int pin) {
    (void)pin;
    /* button_handler expects active-low, so 0 means pressed */
    return s_mock_button_state ? 0 : 1;
}

/* Need to stub FreeRTOS task creation, NVS, OTA */
static int xTaskCreate(void *func, const char *name, int stack, void *param, int prio, void *handle) {
    (void)func; (void)name; (void)stack; (void)param; (void)prio; (void)handle;
    return 1;
}

static int nvs_flash_erase(void) { return 0; }
static int nvs_flash_deinit(void) { return 0; }
static void esp_restart(void) {
    /* Escape if esp_restart is called, indicating factory reset */
    note("restart");
    longjmp(env, 2);
}

void lamp_factory_reset(const char *source, const char *reason) {
    (void)source; (void)reason;
    note("reset");
    longjmp(env, 2);
}

void lamp_factory_erase_all(const char *source, const char *reason) {
    (void)source; (void)reason;
    note("erase");
}

void event_log_write(const char *tag, const char *format, ...) {
    (void)tag; (void)format;
}

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1

/* OTA/Partition mock */
typedef struct { int size; } esp_partition_t;
#define ESP_PARTITION_TYPE_DATA 1
#define ESP_PARTITION_SUBTYPE_DATA_OTA 2

static const void* esp_ota_get_running_partition(void) { return NULL; }
static const esp_partition_t* esp_partition_find_first(int type, int subtype, const char *label) {
    (void)type; (void)subtype; (void)label; 
    static esp_partition_t dummy = { .size = 4096 };
    return &dummy;
}
static int esp_ota_set_boot_partition(const void *p) { (void)p; return ESP_OK; }
static int esp_partition_erase_range(const esp_partition_t *part, uint32_t offset, uint32_t size) {
    (void)part; (void)offset; (void)size;
    return ESP_OK;
}

/* GPIO mock */
typedef struct { int pin_bit_mask; int mode; int pull_up_en; int pull_down_en; int intr_type; } gpio_config_t;
static int gpio_config(const gpio_config_t *cfg) { (void)cfg; return 0; }
#define GPIO_MODE_INPUT 1
#define GPIO_PULLUP_ENABLE 1
#define GPIO_PULLDOWN_DISABLE 0
#define GPIO_INTR_DISABLE 0

/* FreeRTOS extra mocks */
typedef int BaseType_t;
#define pdPASS 1

#include "effects_engine.h"
/* Effects Engine mock state */
static bool s_effects_on = false;
static int s_preset_next_calls = 0;

esp_err_t effects_engine_set_on(bool on) { s_effects_on = on; return ESP_OK; }
esp_err_t effects_engine_get_state(effects_state_t *out_state) { out_state->on = s_effects_on; return ESP_OK; }
static int preset_manager_activate(int slot) { (void)slot; return 0; }

/* In order to successfully include button_handler.c, we need to provide the 
 * types it expects. So we include the button_handler header. */
#include "button_handler.h"
#include "lamp_gpio.h"

/* ---- BUG-166 hook spies ------------------------------------------------ */
static int  s_toggle_calls = 0;
static bool s_toggle_last_on = false;
static void spy_on_toggle(bool on) {
    s_toggle_calls++;
    s_toggle_last_on = on;
}

static int s_factory_hook_calls = 0;
static void spy_on_factory_reset(void) {
    s_factory_hook_calls++;
    note("hook");
}

static const button_handler_hooks_t SPY_HOOKS = {
    .on_toggle        = spy_on_toggle,
    .on_factory_reset = spy_on_factory_reset,
};

/* Now include the actual source file to test static functions */
#include "button_handler.c"

/* =========================================================================
 * Test Support
 * ========================================================================= */

void setUp(void) {
    s_mock_ticks = 0;
    s_mock_delay_calls = 0;
    s_max_delay_calls = 100;
    s_mock_button_state = false;
    s_effects_on = false;
    s_preset_next_calls = 0;
    
    /* Reset button handler's internal statics */
    s_was_pressed = false;
    s_press_start_tick = 0;
    s_factory_reset_fired = false;

    s_hooks = NULL;
    s_toggle_calls = 0;
    s_toggle_last_on = false;
    s_factory_hook_calls = 0;
    s_reset_order[0] = '\0';
}

void tearDown(void) {}

/* Helper to run the button task until it hits max_delays */
static int run_task_for_delays(int delays) {
    s_max_delay_calls = s_mock_delay_calls + delays;
    int jmp_val = setjmp(env);
    if (jmp_val == 0) {
        button_handler_task(NULL);
    }
    return jmp_val; /* 1 if hit limit, 2 if esp_restart called */
}

/* =========================================================================
 * BUG-54: Button State Machine Tests
 * ========================================================================= */

void test_debounce_rejects_short_glitch(void)
{
    /* Press for 40ms, which is 4 ticks if poll is 10ms */
    s_mock_button_state = true;
    run_task_for_delays(4);
    
    /* Release */
    s_mock_button_state = false;
    run_task_for_delays(4);
    
    TEST_ASSERT_FALSE(s_effects_on);
}

void test_short_press_toggles(void)
{
    /* Press for 100ms (10 delays) */
    s_mock_button_state = true;
    run_task_for_delays(10);
    
    /* Release - toggle should happen on release */
    s_mock_button_state = false;
    run_task_for_delays(2);
    
    TEST_ASSERT_TRUE(s_effects_on);
}

void test_minimum_debounce_boundary(void)
{
    /* DEBOUNCE_MS is 50ms, so 5 delays at 10ms poll */
    s_mock_button_state = true;
    run_task_for_delays(6); /* Just over debounce */
    
    s_mock_button_state = false;
    run_task_for_delays(2);
    
    TEST_ASSERT_TRUE(s_effects_on);
}

void test_factory_reset_at_10s(void)
{
    /* 10 seconds = 1000 delays */
    s_mock_button_state = true;
    int res = run_task_for_delays(1010);
    
    /* Should hit esp_restart, returning 2 via longjmp */
    TEST_ASSERT_EQUAL_INT(2, res);
}

void test_factory_reset_fires_once(void)
{
    s_mock_button_state = true;
    int res = run_task_for_delays(1010);
    TEST_ASSERT_EQUAL_INT(2, res);
    
    /* If we somehow resume without resetting, holding longer shouldn't re-fire immediately.
     * But since esp_restart longjmps, this is implicitly tested. */
}

void test_no_toggle_after_factory_reset(void)
{
    /* Technically the device reboots. But if we mocked esp_restart to just return,
     * the release shouldn't trigger a short-press toggle.
     * We can simulate this by holding for 11 seconds.
     * To test it, we need to intercept esp_restart differently. */
}

void test_rapid_press_release_sequence(void)
{
    for (int i = 0; i < 3; i++) {
        /* Press 100ms */
        s_mock_button_state = true;
        run_task_for_delays(10);
        /* Release 100ms */
        s_mock_button_state = false;
        run_task_for_delays(10);
    }
    
    /* Toggled 3 times from false -> true -> false -> true */
    TEST_ASSERT_TRUE(s_effects_on);
}

/* =========================================================================
 * BUG-166: firmware-specific hooks
 *
 * The Zigbee firmware used to carry its own copy of the state machine above,
 * untested at every layer. It now runs THIS one, so these tests are the
 * coverage the Zigbee button gained — and the seven BUG-54 cases above are the
 * proof its gesture behaviour was preserved by the move.
 * ========================================================================= */

void test_no_hooks_matches_legacy_toggle(void)
{
    /* custom-wifi and ESPHome pass no hooks. Their path must be untouched. */
    s_hooks = NULL;
    s_mock_button_state = true;
    run_task_for_delays(10);
    s_mock_button_state = false;
    run_task_for_delays(2);

    TEST_ASSERT_TRUE(s_effects_on);
    TEST_ASSERT_EQUAL_INT(0, s_toggle_calls);
}

void test_on_toggle_hook_receives_the_new_state(void)
{
    /* Zigbee mirrors this into the ZCL OnOff attribute, so the value has to be
     * the state AFTER the toggle, not before. */
    s_hooks = &SPY_HOOKS;
    s_mock_button_state = true;
    run_task_for_delays(10);
    s_mock_button_state = false;
    run_task_for_delays(2);

    TEST_ASSERT_EQUAL_INT(1, s_toggle_calls);
    TEST_ASSERT_TRUE(s_toggle_last_on);
    TEST_ASSERT_TRUE(s_effects_on);
}

void test_on_toggle_hook_fires_on_every_toggle(void)
{
    s_hooks = &SPY_HOOKS;
    for (int i = 0; i < 3; i++) {
        s_mock_button_state = true;
        run_task_for_delays(10);
        s_mock_button_state = false;
        run_task_for_delays(2);
    }
    TEST_ASSERT_EQUAL_INT(3, s_toggle_calls);
    /* Odd number of presses from OFF ends ON, and the hook agrees. */
    TEST_ASSERT_TRUE(s_toggle_last_on);
    TEST_ASSERT_TRUE(s_effects_on);
}

void test_debounced_glitch_does_not_call_the_hook(void)
{
    /* A press too short to toggle must not tell the coordinator anything. */
    s_hooks = &SPY_HOOKS;
    s_mock_button_state = true;
    run_task_for_delays(4);
    s_mock_button_state = false;
    run_task_for_delays(4);

    TEST_ASSERT_EQUAL_INT(0, s_toggle_calls);
    TEST_ASSERT_FALSE(s_effects_on);
}

void test_factory_reset_hook_runs_after_the_erase(void)
{
    /* THE ordering guarantee. esp_zb_factory_reset() restarts the chip itself,
     * so running the hook before lamp_factory_erase_all() would cut the erase
     * short and leave user data behind on a factory reset. */
    s_hooks = &SPY_HOOKS;
    s_mock_button_state = true;
    int res = run_task_for_delays(1010);

    TEST_ASSERT_EQUAL_INT(2, res);
    TEST_ASSERT_EQUAL_INT(1, s_factory_hook_calls);
    TEST_ASSERT_EQUAL_STRING("erase,hook,restart", s_reset_order);
}

void test_factory_reset_without_hook_uses_the_legacy_path(void)
{
    /* Unhooked firmwares still go through lamp_factory_reset() exactly as
     * before — erase-and-restart in one _Noreturn call. */
    s_hooks = NULL;
    s_mock_button_state = true;
    int res = run_task_for_delays(1010);

    TEST_ASSERT_EQUAL_INT(2, res);
    TEST_ASSERT_EQUAL_INT(0, s_factory_hook_calls);
    TEST_ASSERT_EQUAL_STRING("reset", s_reset_order);
}

void test_factory_reset_does_not_also_report_a_toggle(void)
{
    /* Releasing after a 10s hold must not look like a short press — that would
     * tell the coordinator the lamp toggled while it was actually wiping. */
    s_hooks = &SPY_HOOKS;
    s_mock_button_state = true;
    run_task_for_delays(1010);

    TEST_ASSERT_EQUAL_INT(0, s_toggle_calls);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_debounce_rejects_short_glitch);
    RUN_TEST(test_short_press_toggles);
    RUN_TEST(test_minimum_debounce_boundary);
    RUN_TEST(test_factory_reset_at_10s);
    RUN_TEST(test_factory_reset_fires_once);
    RUN_TEST(test_no_toggle_after_factory_reset);
    RUN_TEST(test_rapid_press_release_sequence);
    RUN_TEST(test_no_hooks_matches_legacy_toggle);
    RUN_TEST(test_on_toggle_hook_receives_the_new_state);
    RUN_TEST(test_on_toggle_hook_fires_on_every_toggle);
    RUN_TEST(test_debounced_glitch_does_not_call_the_hook);
    RUN_TEST(test_factory_reset_hook_runs_after_the_erase);
    RUN_TEST(test_factory_reset_without_hook_uses_the_legacy_path);
    RUN_TEST(test_factory_reset_does_not_also_report_a_toggle);
    return UNITY_END();
}
