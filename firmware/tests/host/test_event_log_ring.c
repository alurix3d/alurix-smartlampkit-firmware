// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Event Log RAM Ring Unit Tests (BUG-193 / BUG-87)
 *
 * The in-RAM ring is the event log's primary sink: it is what the serial
 * DUMP_LOG serves, and — since BUG-193 — what GET /api/log falls back to when
 * file persistence is off (setup-portal) or has failed (the BUG-281 shape,
 * where a dead filesystem turned every write into a silent no-op).
 *
 * That makes event_log_read_ram() load-bearing on a path a customer reaches
 * while debugging a broken device, so it is tested here rather than only on
 * hardware. The real module is compiled in via #include with FreeRTOS and
 * esp_timer shimmed below, so these assertions run against shipped code.
 *
 * CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT is left undefined, so the file backend
 * compiles out — this suite covers the always-present half. The file half
 * needs a real littlefs mount and is covered on hardware (CW-15, EL-*).
 */

#include "unity.h"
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

/* The mutex comes from mocks/freertos/semphr.h (a no-op sentinel — host tests
 * are single-threaded) and the clock from mocks/esp_timer.h, whose
 * g_mock_esp_timer_us these tests drive directly.
 *
 * s_now_us is a readable alias for that fake clock; assigning it is how a test
 * says "the device has been up this long". */
#define s_now_us g_mock_esp_timer_us

/* mocks/sdkconfig.h sets CONFIG_SMARTLAMP_TEST_API=1, so event_log.c compiles
 * its TEST:* command branch. Those handlers are unreachable here (the serial
 * task never runs), but they still have to link — supply the few symbols they
 * name rather than special-casing the module's config, so this suite compiles
 * the same source a test-API device does. */
static inline unsigned esp_get_free_heap_size(void) { return 123456u; }

#include "esp_err.h"
#include "esp_timer.h"
#include "event_log.h"
#include "event_log.c"

/* BUG-294 TEST:SET_PWR_ON_RAW seam — execution is verified on hardware */
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { (void)h; (void)k; (void)v; return ESP_OK; }
/* BUG-28 test hooks — execution is verified on hardware */
bool lamp_heap_monitor_test_alloc(size_t bytes) { (void)bytes; return true; }
void lamp_heap_monitor_test_free(void) {}
/* BUG-369: the replies also report the monitor's state — verified in
 * test_heap_monitor.c against the real module, and on hardware by CW-91 */
bool lamp_heap_monitor_is_low(void) { return false; }
uint32_t lamp_heap_monitor_last_free(void) { return 123456u; }
uint8_t thermal_manager_get_cap_pct(void) { return 100; }
float thermal_manager_get_temp(void) { return 25.0f; }
bool thermal_manager_is_faulted(void) { return false; }
bool thermal_manager_is_throttling(void) { return false; }
bool thermal_manager_is_high_temp_profile(void) { return false; }
void thermal_manager_set_mock_temp(float t) { (void)t; }
void thermal_manager_clear_mock_temp(void) {}
void thermal_manager_set_mock_adc_mv(int mv) { (void)mv; }
void thermal_manager_clear_mock_adc(void) {}
float effects_engine_get_transfer_cap(void) { return 1.0f; }
/* BUG-166 / BUG-236 test hooks, same story — named by the TEST:* branch. */
void button_handler_sim_press(uint32_t hold_ms) { (void)hold_ms; }
esp_err_t preset_manager_truncate_for_test(uint8_t slot) { (void)slot; return ESP_OK; }

/* ── Capture sink ───────────────────────────────────────────────────────── */

#define CAP_MAX 8192
static char s_cap[CAP_MAX];
static size_t s_cap_len;

static void capture(void *ctx, const char *chunk, size_t len) {
    (void)ctx;
    if (s_cap_len + len >= CAP_MAX) len = CAP_MAX - s_cap_len - 1;
    memcpy(s_cap + s_cap_len, chunk, len);
    s_cap_len += len;
    s_cap[s_cap_len] = '\0';
}

static const char *drain(void) {
    s_cap_len = 0;
    s_cap[0] = '\0';
    event_log_read_ram(capture, NULL);
    return s_cap;
}

void setUp(void)
{
    /* Reset the module's file-scope state between tests. */
    s_log_mutex = NULL;
    s_now_us = 0;
    event_log_init();
}

void tearDown(void) {}

/* ── Tests ──────────────────────────────────────────────────────────────── */

void test_write_then_read_round_trips(void)
{
    event_log_write("boot", "hello");
    TEST_ASSERT_EQUAL_STRING("[0:00:00.000] [boot] hello\n", drain());
}

void test_entry_format_is_uptime_tag_message(void)
{
    /* REQ §13.3: [H:MM:SS.mmm] [tag] message — uptime, never wall clock, so
     * the format is identical on Zigbee, which has no NTP. */
    s_now_us = ((3LL * 3600 + 4 * 60 + 5) * 1000 + 6) * 1000;
    event_log_write("wifi", "STA Disconnected (Reason: %d)", 201);
    TEST_ASSERT_EQUAL_STRING(
        "[3:04:05.006] [wifi] STA Disconnected (Reason: 201)\n", drain());
}

void test_entries_stream_oldest_first(void)
{
    event_log_write("a", "one");
    s_now_us = 1500 * 1000;
    event_log_write("b", "two");
    TEST_ASSERT_EQUAL_STRING(
        "[0:00:00.000] [a] one\n[0:00:01.500] [b] two\n", drain());
}

void test_empty_log_streams_nothing(void)
{
    /* GET /api/log calls this on a device that has logged nothing yet — it
     * must produce an empty body, not garbage from an uninitialised ring. */
    TEST_ASSERT_EQUAL_STRING("", drain());
}

void test_ring_wraps_and_drops_oldest(void)
{
    /* The ring is 2 KB. Past that, the OLDEST entries go — a log that dropped
     * the newest would be useless for post-failure diagnosis. */
    for (int i = 0; i < 200; i++) {
        s_now_us = (int64_t)i * 1000 * 1000;
        event_log_write("fill", "entry %03d padding padding padding", i);
    }
    const char *out = drain();

    TEST_ASSERT_NULL_MESSAGE(strstr(out, "entry 000"),
        "the oldest entry survived a full wrap");
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(out, "entry 199"),
        "the newest entry was dropped instead of the oldest");
    TEST_ASSERT_LESS_OR_EQUAL_UINT(LOG_BUFFER_SIZE, (unsigned)strlen(out));
}

void test_wrapped_ring_streams_in_two_spans(void)
{
    /* Once wrapped, the content is split across the end and start of the
     * buffer. It must still come out in chronological order — a naive
     * head-to-tail copy would emit the two halves backwards. */
    for (int i = 0; i < 200; i++) {
        s_now_us = (int64_t)i * 1000 * 1000;
        event_log_write("seq", "entry %03d padding padding padding", i);
    }
    const char *out = drain();

    const char *a = strstr(out, "entry 198");
    const char *b = strstr(out, "entry 199");
    TEST_ASSERT_NOT_NULL(a);
    TEST_ASSERT_NOT_NULL(b);
    TEST_ASSERT_TRUE_MESSAGE(a < b, "wrapped ring streamed out of order");
}

void test_long_message_is_truncated_not_overflowed(void)
{
    /* A caller can pass an arbitrarily long format result. It must be clipped
     * to one entry with its newline intact, never run past the line buffer. */
    char huge[512];
    memset(huge, 'x', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = '\0';

    event_log_write("ota", "%s", huge);
    const char *out = drain();

    size_t len = strlen(out);
    TEST_ASSERT_LESS_OR_EQUAL_UINT(LOG_LINE_MAX, (unsigned)len);
    TEST_ASSERT_EQUAL_CHAR_MESSAGE('\n', out[len - 1],
        "a truncated entry lost its newline, running two entries together");
}

void test_null_tag_or_format_is_ignored(void)
{
    event_log_write(NULL, "orphan");
    event_log_write("tag", NULL);
    TEST_ASSERT_EQUAL_STRING("", drain());
}

void test_write_before_init_is_dropped_not_crash(void)
{
    /* event_log_write() is called from shared modules that may run before
     * app_main gets to event_log_init(). Dropping is fine; faulting is not. */
    s_log_mutex = NULL;
    event_log_write("early", "before init");
    TEST_ASSERT_EQUAL_STRING("", drain());
}

void test_read_ram_tolerates_null_sink(void)
{
    event_log_write("boot", "hello");
    event_log_read_ram(NULL, NULL);  /* must not fault */
}

void test_storage_inactive_without_the_flag(void)
{
    /* BUG-193: /api/log picks its source from this. Compiled without
     * persistence it must report false, so the handler serves the RAM ring
     * rather than an empty file section. */
    TEST_ASSERT_FALSE(event_log_storage_active());
}

void test_attach_storage_reports_unsupported_when_compiled_out(void)
{
    TEST_ASSERT_EQUAL(ESP_ERR_NOT_SUPPORTED, event_log_attach_storage());
    TEST_ASSERT_FALSE(event_log_storage_active());
}

void test_read_persisted_streams_nothing_when_compiled_out(void)
{
    event_log_write("boot", "hello");
    s_cap_len = 0;
    s_cap[0] = '\0';
    event_log_read_persisted(capture, NULL);
    TEST_ASSERT_EQUAL_STRING("", s_cap);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_write_then_read_round_trips);
    RUN_TEST(test_entry_format_is_uptime_tag_message);
    RUN_TEST(test_entries_stream_oldest_first);
    RUN_TEST(test_empty_log_streams_nothing);
    RUN_TEST(test_ring_wraps_and_drops_oldest);
    RUN_TEST(test_wrapped_ring_streams_in_two_spans);
    RUN_TEST(test_long_message_is_truncated_not_overflowed);
    RUN_TEST(test_null_tag_or_format_is_ignored);
    RUN_TEST(test_write_before_init_is_dropped_not_crash);
    RUN_TEST(test_read_ram_tolerates_null_sink);
    RUN_TEST(test_storage_inactive_without_the_flag);
    RUN_TEST(test_attach_storage_reports_unsupported_when_compiled_out);
    RUN_TEST(test_read_persisted_streams_nothing_when_compiled_out);
    return UNITY_END();
}
