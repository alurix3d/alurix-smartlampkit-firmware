// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Event Log TEST:* Commands Without the Lamp Runtime
 * (SP-19)
 *
 * The setup portal links none of the shared lamp runtime (thermal manager,
 * presets, button handler, effects engine). Its build defines
 * SMARTLAMP_NO_LAMP_RUNTIME for the shared component so event_log.c's
 * test-API serial commands that drive that runtime answer TEST_FAIL rather
 * than pulling it all into the factory image — ~4 KB of a partition with a
 * few hundred bytes to spare.
 *
 * This suite compiles the REAL module the way the portal's test-API build
 * does, and — unlike test_event_log_ring.c — supplies none of the runtime's
 * symbols. So the link itself is the first assertion: if event_log.c named
 * thermal_manager_*, preset_manager_*, button_handler_* or effects_engine_*
 * under this define, this executable would not build. The tests then check
 * what the portal's serial console actually answers.
 */

#include "unity.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

/* ── Shims for the ESP-IDF/FreeRTOS surface event_log.c uses ────────────── */

#define ESP_LOGI(tag, fmt, ...) ((void)0)
#define ESP_LOGE(tag, fmt, ...) ((void)0)
#define ESP_LOGW(tag, fmt, ...) ((void)0)

typedef void *TaskHandle_t;
typedef int BaseType_t;
#define pdPASS 1
#define pdTRUE 1
#define pdFALSE 0
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) (ms)

static BaseType_t xTaskCreate(void *fn, const char *name, int stack,
                              void *param, int prio, void *handle) {
    (void)fn; (void)name; (void)stack; (void)param; (void)prio; (void)handle;
    return pdPASS;
}
static void vTaskDelay(uint32_t ticks) { (void)ticks; }

static inline unsigned esp_get_free_heap_size(void) { return 123456u; }

/* Console replies go through printf; capture them. stdio.h is already in, so
 * the module's own #include of it does not redeclare the renamed function. */
static char s_out[512];
static size_t s_out_len;

static int capture_printf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(s_out + s_out_len, sizeof(s_out) - s_out_len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        s_out_len += (size_t)n;
        if (s_out_len >= sizeof(s_out)) {
            s_out_len = sizeof(s_out) - 1;
        }
    }
    return n;
}
#define printf capture_printf

/* The portal's build: test API on (mocks/sdkconfig.h), no lamp runtime. */
#define SMARTLAMP_NO_LAMP_RUNTIME 1

#include "esp_err.h"
#include "esp_timer.h"
#include "event_log.h"
#include "event_log.c"

#undef printf

/* What the portal does link: the heap monitor and NVS. */
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { (void)h; (void)k; (void)v; return ESP_OK; }
bool lamp_heap_monitor_test_alloc(size_t bytes) { (void)bytes; return true; }
void lamp_heap_monitor_test_free(void) {}
bool lamp_heap_monitor_is_low(void) { return false; }
uint32_t lamp_heap_monitor_last_free(void) { return 123456u; }

static const char *run(const char *line)
{
    s_out_len = 0;
    s_out[0] = '\0';
    float arg = 0.0f;
    execute_serial_command(event_log_parse_command(line, &arg), arg);
    return s_out;
}

void setUp(void) {}
void tearDown(void) {}

/* ── Tests ──────────────────────────────────────────────────────────────── */

void test_runtime_commands_answer_test_fail(void)
{
    /* An answer, never a silence a bench script would wait out. */
    const char *lines[] = {
        "TEST:GET_THERMAL", "TEST:SET_TEMP 85", "TEST:CLEAR_TEMP",
        "TEST:SET_ADC_MV 900", "TEST:CLEAR_ADC", "TEST:TRUNCATE_PRESET 1",
        "TEST:BUTTON 50", "TEST:GET_XFER_CAP",
    };
    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        TEST_ASSERT_NOT_EQUAL_MESSAGE(EVENT_LOG_CMD_NONE,
                                      event_log_parse_command(lines[i], &(float){0}),
                                      lines[i]);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("TEST_FAIL\n", run(lines[i]), lines[i]);
    }
}

void test_portal_commands_still_work(void)
{
    /* The heap and crash hooks are what the portal's suites drive. */
    TEST_ASSERT_EQUAL_STRING("TEST_HEAP free=123456 low=0\n", run("TEST:GET_HEAP"));
    TEST_ASSERT_EQUAL_STRING("TEST_OK free=123456 low=0\n", run("TEST:ALLOC_HEAP 4096"));
    TEST_ASSERT_EQUAL_STRING("TEST_OK free=123456 low=0\n", run("TEST:FREE_HEAP"));
    TEST_ASSERT_EQUAL_STRING("TEST_OK\n", run("TEST:CRASH"));
}

static bool fake_zb_sink(const char *line)
{
    if (strncmp(line, "TEST:ZB_CHANNEL ", 16) == 0) {
        capture_printf("TEST_OK sink=%s\n", line + 16);
        return true;
    }
    return false;
}

void test_custom_test_cmd_sink_intercepts_before_shared_parser(void)
{
    event_log_set_test_cmd_sink(fake_zb_sink);
    s_out_len = 0;
    s_out[0] = '\0';
    dispatch_serial_line("TEST:ZB_CHANNEL 20", false);
    TEST_ASSERT_EQUAL_STRING("TEST_OK sink=20\n", s_out);

    /* Truncated lines never reach the sink */
    s_out_len = 0;
    s_out[0] = '\0';
    dispatch_serial_line("TEST:ZB_CHANNEL 20", true);
    TEST_ASSERT_EQUAL_STRING("", s_out);

    /* Unclaimed lines still fall through to execute_serial_command */
    s_out_len = 0;
    s_out[0] = '\0';
    dispatch_serial_line("TEST:GET_HEAP", false);
    TEST_ASSERT_EQUAL_STRING("TEST_HEAP free=123456 low=0\n", s_out);

    event_log_set_test_cmd_sink(NULL);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_runtime_commands_answer_test_fail);
    RUN_TEST(test_portal_commands_still_work);
    RUN_TEST(test_custom_test_cmd_sink_intercepts_before_shared_parser);
    return UNITY_END();
}
