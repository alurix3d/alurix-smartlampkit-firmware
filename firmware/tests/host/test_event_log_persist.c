// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Event Log File Sink Unit Tests (BUG-289)
 *
 * test_event_log_ring.c covers the always-present RAM half with persistence
 * compiled OUT. This suite is the other half: CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
 * is defined, so the file backend is compiled in and its behaviour is pinned
 * here rather than only on hardware.
 *
 * The property that matters most is a negative one. BUG-193 gave
 * event_log_write() a file sink and wired it inline, so the caller paid for
 * stat() + fopen() + fwrite() + fclose() through VFS and littlefs on its own
 * stack. AGENTS.md §5 tells every component to log through this function, and
 * several of them live on 2–4 KB tasks. The one that went over was "sys_evt",
 * the 2304-byte esp_event task every Wi-Fi handler runs on: it overflowed by
 * eight bytes opening the log file, and CONFIG_ESP_SYSTEM_HW_STACK_GUARD=y
 * turned that into "Guru Meditation Error: Core 0 panic'ed (Stack protection
 * fault)".
 *
 * A host suite cannot measure a device stack. What it CAN do is assert the
 * thing that made the stack cost appear at all: that event_log_write() does
 * no filesystem work in the caller's context. The file layer below is
 * counted, and test_write_does_no_file_io_in_caller_context fails against the
 * pre-BUG-289 module and passes against this one.
 */

#include "unity.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdlib.h>

/* Real headers first, so the interception macros below rewrite only the call
 * sites inside event_log.c and never the declarations themselves. */
#include <stdio.h>
#include <sys/stat.h>
#include <errno.h>

/* ── Shims for the ESP-IDF/FreeRTOS surface event_log.c uses ────────────── */

#define ESP_LOGI(tag, fmt, ...) ((void)0)
#define ESP_LOGE(tag, fmt, ...) ((void)0)
#define ESP_LOGW(tag, fmt, ...) ((void)0)

typedef void *TaskHandle_t;
typedef int BaseType_t;
typedef unsigned int UBaseType_t;
#define pdPASS 1
#define pdTRUE 1
#define pdFALSE 0
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) (ms)

/* The writer task is never scheduled here; tests drive file_writer_step()
 * directly, which is why it was split out of the loop. */
static BaseType_t xTaskCreate(void *fn, const char *name, int stack,
                              void *param, int prio, void *handle) {
    (void)fn; (void)name; (void)stack; (void)param; (void)prio; (void)handle;
    return pdPASS;
}
static void vTaskDelay(uint32_t ticks) { (void)ticks; }
static UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t t) {
    (void)t;
    return 4096;
}

/* ── A real fixed-capacity FIFO, standing in for the FreeRTOS queue ─────── */

typedef struct {
    size_t         item_size;
    size_t         depth;
    size_t         count;
    size_t         head;
    unsigned char *buf;
} mock_queue_t;
typedef mock_queue_t *QueueHandle_t;

static QueueHandle_t xQueueCreate(size_t depth, size_t item_size)
{
    mock_queue_t *q = calloc(1, sizeof(*q));
    if (!q) return NULL;
    q->item_size = item_size;
    q->depth = depth;
    q->buf = calloc(depth, item_size);
    if (!q->buf) { free(q); return NULL; }
    return q;
}

static void vQueueDelete(QueueHandle_t q)
{
    if (!q) return;
    free(q->buf);
    free(q);
}

static BaseType_t xQueueSend(QueueHandle_t q, const void *item, uint32_t ticks)
{
    (void)ticks;
    if (!q || q->count == q->depth) return pdFALSE;
    size_t tail = (q->head + q->count) % q->depth;
    memcpy(q->buf + tail * q->item_size, item, q->item_size);
    q->count++;
    return pdTRUE;
}

static BaseType_t xQueueReceive(QueueHandle_t q, void *item, uint32_t ticks)
{
    (void)ticks;
    if (!q || q->count == 0) return pdFALSE;
    memcpy(item, q->buf + q->head * q->item_size, q->item_size);
    q->head = (q->head + 1) % q->depth;
    q->count--;
    return pdTRUE;
}

/* ── The counted file layer ─────────────────────────────────────────────── */

/* One in-memory "file" per path the module touches. Bigger than LOG_FILE_MAX
 * so the rotation test can fill the active log to its threshold. */
#define FAKE_MAX 20480
typedef struct {
    const char *path;
    char        data[FAKE_MAX];
    size_t      len;
    bool        exists;
} fake_file_t;

static fake_file_t s_active = { .path = "/littlefs/events.log" };
static fake_file_t s_backup = { .path = "/littlefs/events.log.1" };

/* Every call the module makes into the file layer, counted. The BUG-289
 * assertion is that these do not move during event_log_write(). */
static int s_ops;

typedef struct { fake_file_t *f; bool append; } fake_handle_t;
static fake_handle_t s_handle;

static fake_file_t *by_path(const char *path)
{
    if (strcmp(path, s_active.path) == 0) return &s_active;
    if (strcmp(path, s_backup.path) == 0) return &s_backup;
    return NULL;
}

static FILE *fake_fopen(const char *path, const char *mode)
{
    s_ops++;
    fake_file_t *f = by_path(path);
    if (!f) return NULL;
    if (mode[0] == 'r' && !f->exists) return NULL;
    if (mode[0] == 'w') { f->len = 0; f->data[0] = '\0'; }
    f->exists = true;
    s_handle.f = f;
    s_handle.append = (mode[0] == 'a');
    return (FILE *)&s_handle;
}

static size_t fake_fwrite(const void *src, size_t sz, size_t n, FILE *fp)
{
    s_ops++;
    fake_handle_t *h = (fake_handle_t *)fp;
    size_t len = sz * n;
    if (!h || !h->f || h->f->len + len > FAKE_MAX) return 0;
    memcpy(h->f->data + h->f->len, src, len);
    h->f->len += len;
    h->f->data[h->f->len] = '\0';
    return n;
}

static size_t fake_fread(void *dst, size_t sz, size_t n, FILE *fp)
{
    s_ops++;
    (void)dst; (void)sz; (void)n; (void)fp;
    return 0;   /* the read path is covered by test_event_log_ring's sink tests */
}

static int fake_fclose(FILE *fp) { s_ops++; (void)fp; return 0; }

static int fake_stat(const char *path, struct stat *st)
{
    s_ops++;
    fake_file_t *f = by_path(path);
    if (!f || !f->exists) return -1;
    memset(st, 0, sizeof(*st));
    st->st_size = (off_t)f->len;
    return 0;
}

static int fake_rename(const char *from, const char *to)
{
    s_ops++;
    fake_file_t *a = by_path(from), *b = by_path(to);
    if (!a || !b || !a->exists) return -1;
    memcpy(b->data, a->data, a->len);
    b->len = a->len;
    b->data[b->len] = '\0';
    b->exists = true;
    a->len = 0;
    a->data[0] = '\0';
    a->exists = false;
    return 0;
}

static int fake_remove(const char *path)
{
    s_ops++;
    fake_file_t *f = by_path(path);
    if (!f) return -1;
    f->exists = false;
    f->len = 0;
    f->data[0] = '\0';
    return 0;
}

/* Function-like on purpose. `stat` is a struct tag as well as a function, and
 * a bare object-like macro would rewrite event_log.c's `struct stat st;` into
 * `struct fake_stat st;`. A function-like macro expands only before a `(`. */
#define fopen(p, m)        fake_fopen((p), (m))
#define fwrite(s, z, n, f) fake_fwrite((s), (z), (n), (f))
#define fread(d, z, n, f)  fake_fread((d), (z), (n), (f))
#define fclose(f)          fake_fclose((f))
#define stat(p, s)         fake_stat((p), (s))
#define rename(a, b)       fake_rename((a), (b))
#define remove(p)          fake_remove((p))

/* mocks/esp_timer.h drives the clock; s_now_us is the readable alias the ring
 * suite uses too. */
#define s_now_us g_mock_esp_timer_us

/* Compile the file backend in — the whole point of this suite. */
#define CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT 1

/* Named by the TEST:* branch that mocks/sdkconfig.h turns on, and reached
 * through a cast — so it has to be visible before the module is included. */
static inline unsigned esp_get_free_heap_size(void) { return 123456u; }

#include "esp_err.h"
#include "esp_timer.h"
#include "event_log.h"

/* SH-13: the mock mutex is a no-op, so record which handles are held to let
 * a sink see whether it was called with the log mutex taken. The mock hands
 * every mutex the same handle, so this answers "is any mutex held" — enough
 * for event_log_read_ram(), which takes only the log mutex. */
#include "freertos/semphr.h"
static SemaphoreHandle_t s_held[4];
static int s_held_n;
static int counted_take(SemaphoreHandle_t h, unsigned long ticks)
{
    (void)ticks;
    if (s_held_n < 4) s_held[s_held_n++] = h;
    return 1;
}
static int counted_give(SemaphoreHandle_t h)
{
    for (int i = s_held_n - 1; i >= 0; i--) {
        if (s_held[i] == h) { s_held[i] = s_held[--s_held_n]; break; }
    }
    return 1;
}
#define xSemaphoreTake(h, t) counted_take((h), (t))
#define xSemaphoreGive(h)    counted_give((h))

#include "event_log.c"

/* The rest of the TEST:* surface. Unreachable here — the serial task never
 * runs — but they still have to link. */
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
void button_handler_sim_press(uint32_t hold_ms) { (void)hold_ms; }
esp_err_t preset_manager_truncate_for_test(uint8_t slot) { (void)slot; return ESP_OK; }

/* ── Helpers ────────────────────────────────────────────────────────────── */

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

static const char *ram(void) {
    s_cap_len = 0;
    s_cap[0] = '\0';
    event_log_read_ram(capture, NULL);
    return s_cap;
}

/* Run the writer until the queue is empty, as the real task would. */
static int drain_writer(void)
{
    int written = 0;
    while (file_writer_step(0)) written++;
    return written;
}

/* Arm persistence and settle. event_log_attach_storage() logs one entry of
 * its own ("Persistent event log armed"), so drain that through and clear
 * both sinks — every test below then starts from an empty, armed log. */
static void arm_and_settle(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, event_log_attach_storage());
    drain_writer();

    s_active.len = 0; s_active.data[0] = '\0';
    s_backup.len = 0; s_backup.data[0] = '\0'; s_backup.exists = false;
    s_log_head = 0;   s_log_tail = 0;          s_log_full = false;
    s_dropped = 0;
    s_ops = 0;
}

void setUp(void)
{
    /* Reset the module's file-scope state between tests. */
    if (s_file_q) { vQueueDelete(s_file_q); s_file_q = NULL; }
    s_log_mutex = NULL;
    s_file_mutex = NULL;
    s_storage_ready = false;
    s_dropped = 0;
    s_now_us = 0;

    memset(&s_active, 0, sizeof(s_active));
    s_active.path = "/littlefs/events.log";
    memset(&s_backup, 0, sizeof(s_backup));
    s_backup.path = "/littlefs/events.log.1";

    s_held_n = 0;
    event_log_init();
    s_ops = 0;
}

void tearDown(void) {}

/* ── Tests ──────────────────────────────────────────────────────────────── */

void test_write_does_no_file_io_in_caller_context(void)
{
    /* BUG-289. This is the regression that panicked POST /api/reboot: the
     * caller of event_log_write() must not touch the filesystem, because it
     * may be running on a 2–4 KB task and littlefs through stdio does not fit
     * there. Before the fix every write did fopen/fwrite/fclose inline and
     * s_ops lands on 4 (stat + fopen + fwrite + fclose). */
    arm_and_settle();
    TEST_ASSERT_TRUE(event_log_storage_active());

    event_log_write("api", "Reboot triggered via API");

    TEST_ASSERT_EQUAL_INT_MESSAGE(
        0, s_ops,
        "event_log_write() touched the file layer on the caller's stack");
}

void test_queued_entry_reaches_the_file_when_the_writer_runs(void)
{
    /* The flip side: deferring it must not lose it. */
    arm_and_settle();

    event_log_write("api", "Reboot triggered via API");
    TEST_ASSERT_EQUAL_INT(1, drain_writer());

    TEST_ASSERT_EQUAL_STRING("[0:00:00.000] [api] Reboot triggered via API\n",
                             s_active.data);
}

void test_file_and_ram_entries_are_byte_identical(void)
{
    /* BUG-193 made one formatter serve both sinks so they could not drift.
     * Moving the file write to another task must not reintroduce the drift. */
    arm_and_settle();
    s_now_us = ((3LL * 3600 + 4 * 60 + 5) * 1000 + 6) * 1000;

    event_log_write("wifi", "STA Disconnected (Reason: %d)", 201);
    drain_writer();

    TEST_ASSERT_EQUAL_STRING("[3:04:05.006] [wifi] STA Disconnected (Reason: 201)\n",
                             s_active.data);
    TEST_ASSERT_EQUAL_STRING(s_active.data, ram());
}

void test_entries_reach_the_file_in_order(void)
{
    arm_and_settle();

    event_log_write("a", "one");
    s_now_us = 1500 * 1000;
    event_log_write("b", "two");
    TEST_ASSERT_EQUAL_INT(2, drain_writer());

    TEST_ASSERT_EQUAL_STRING("[0:00:00.000] [a] one\n[0:00:01.500] [b] two\n",
                             s_active.data);
}

void test_writes_before_attach_are_flushed_at_attach(void)
{
    /* Boot milestones are written before littlefs is mounted. They still have
     * to land in the file, and they still have to land in order. */
    event_log_write("boot", "Custom Wi-Fi Boot");
    s_now_us = 470 * 1000;
    event_log_write("preset", "Slot 6 restored");

    TEST_ASSERT_EQUAL(ESP_OK, event_log_attach_storage());

    TEST_ASSERT_NOT_NULL(strstr(s_active.data, "[0:00:00.000] [boot] Custom Wi-Fi Boot\n"));
    TEST_ASSERT_NOT_NULL(strstr(s_active.data, "[0:00:00.470] [preset] Slot 6 restored\n"));
    TEST_ASSERT_TRUE(strstr(s_active.data, "[boot]") < strstr(s_active.data, "[preset]"));
}

void test_full_queue_drops_the_file_copy_and_keeps_the_ram_ring(void)
{
    /* Overflow must degrade, never block the logging task and never lose the
     * sink /api/log falls back to. */
    arm_and_settle();

    for (int i = 0; i < FS_QUEUE_DEPTH + 4; i++) {
        event_log_write("fx", "entry %d", i);
    }

    TEST_ASSERT_EQUAL_UINT32(4, s_dropped);
    TEST_ASSERT_EQUAL_INT(FS_QUEUE_DEPTH, drain_writer());

    /* Every one of them is still readable from RAM. */
    const char *r = ram();
    for (int i = 0; i < FS_QUEUE_DEPTH + 4; i++) {
        char needle[32];
        snprintf(needle, sizeof(needle), "[fx] entry %d\n", i);
        TEST_ASSERT_NOT_NULL_MESSAGE(strstr(r, needle),
                                     "dropped entry missing from the RAM ring");
    }
}

void test_writes_are_dropped_while_persistence_is_unarmed(void)
{
    /* Before attach there is no queue; the write must be RAM-only and must
     * not be counted as a drop. */
    event_log_write("boot", "pre-mount");
    TEST_ASSERT_EQUAL_UINT32(0, s_dropped);
    TEST_ASSERT_EQUAL_INT(0, s_ops);
    TEST_ASSERT_FALSE(event_log_storage_active());
    TEST_ASSERT_EQUAL_STRING("[0:00:00.000] [boot] pre-mount\n", ram());
}

void test_attach_is_idempotent(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, event_log_attach_storage());
    size_t after_first = s_active.len;
    TEST_ASSERT_EQUAL(ESP_OK, event_log_attach_storage());
    TEST_ASSERT_EQUAL_size_t(after_first, s_active.len);
}

void test_rotation_moves_the_active_log_to_backup(void)
{
    /* REQ §13.3's 32 KB = 16 KB active + 16 KB backup. Rotation happens on
     * the writer now, not the caller. */
    arm_and_settle();
    memset(s_active.data, 'x', LOG_FILE_MAX);
    s_active.len = LOG_FILE_MAX;      /* at the threshold */
    s_active.exists = true;

    event_log_write("fx", "after rotation");
    drain_writer();

    TEST_ASSERT_TRUE(s_backup.exists);
    TEST_ASSERT_EQUAL_size_t(LOG_FILE_MAX, s_backup.len);
    TEST_ASSERT_EQUAL_STRING("[0:00:00.000] [fx] after rotation\n", s_active.data);
}

void test_attach_fopen_failure_does_not_leak_queue_or_task(void)
{
    /* Make LOG_FILE unopenable by pointing s_active.path away from LOG_FILE */
    s_active.path = "/littlefs/unmounted";
    TEST_ASSERT_EQUAL(ESP_FAIL, event_log_attach_storage());
    TEST_ASSERT_FALSE(event_log_storage_active());
    TEST_ASSERT_NULL_MESSAGE(s_file_q,
        "failed fopen in event_log_attach_storage leaked s_file_q");
}

static bool s_sink_saw_lock_held;
static size_t s_sink_bytes;
static void lock_probe_sink(void *ctx, const char *chunk, size_t len)
{
    (void)ctx; (void)chunk;
    for (int i = 0; i < s_held_n; i++) {
        if (s_held[i] == s_log_mutex) s_sink_saw_lock_held = true;
    }
    s_sink_bytes += len;
}

void test_read_ram_streams_outside_the_log_mutex(void)
{
    /* SH-13: /api/log and DUMP_LOG stream to a socket or USB serial, both of
     * which can block. With the mutex held across that, event_log_write()
     * timed out after 100 ms and dropped concurrent events. */
    event_log_write("t", "one");
    event_log_write("t", "two");
    s_sink_saw_lock_held = false;
    s_sink_bytes = 0;
    event_log_read_ram(lock_probe_sink, NULL);
    TEST_ASSERT_FALSE_MESSAGE(s_sink_saw_lock_held,
        "event_log_read_ram() called its sink with the log mutex held");
    TEST_ASSERT_EQUAL(0, s_held_n);
    TEST_ASSERT_EQUAL(s_log_head, s_sink_bytes);

    const char *text = ram();
    TEST_ASSERT_NOT_NULL(strstr(text, "[t] one\n"));
    TEST_ASSERT_NOT_NULL(strstr(text, "[t] two\n"));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_write_does_no_file_io_in_caller_context);
    RUN_TEST(test_queued_entry_reaches_the_file_when_the_writer_runs);
    RUN_TEST(test_file_and_ram_entries_are_byte_identical);
    RUN_TEST(test_entries_reach_the_file_in_order);
    RUN_TEST(test_writes_before_attach_are_flushed_at_attach);
    RUN_TEST(test_full_queue_drops_the_file_copy_and_keeps_the_ram_ring);
    RUN_TEST(test_writes_are_dropped_while_persistence_is_unarmed);
    RUN_TEST(test_attach_is_idempotent);
    RUN_TEST(test_rotation_moves_the_active_log_to_backup);
    RUN_TEST(test_attach_fopen_failure_does_not_leak_queue_or_task);
    RUN_TEST(test_read_ram_streams_outside_the_log_mutex);
    return UNITY_END();
}
