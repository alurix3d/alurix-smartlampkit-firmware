// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Event log (BUG-193 / BUG-87)
 *
 * Two sinks, one of which is optional.
 *
 * The RAM ring is always present and is the primary sink: it is what DUMP_LOG
 * serves, and it keeps working when the filesystem is absent, unmounted or
 * corrupt. It covers the current boot only.
 *
 * The file backend (CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT) satisfies REQ §13.3
 * — a 32 KB circular log on the shared littlefs partition surviving reboots and
 * firmware switches, so a customer can extract diagnostics after a failure. It
 * is armed by event_log_attach_storage() once whoever owns the partition has
 * mounted it, and everything the ring accumulated before that point is flushed
 * at attach so boot milestones are not lost to ordering.
 *
 * History: this file was event_log.c until BUG-10 replaced it with a RAM-only
 * event_log_lite.c, so the setup portal could drop the littlefs/VFS dependency
 * and fit its partition. Correct for the portal — but the swap lived in
 * firmware/shared/, so custom-wifi and zigbee silently lost persistence too,
 * and custom-wifi's GET /api/log went on reading a file nothing wrote for
 * fifteen months. The Kconfig flag is what keeps both needs satisfiable at
 * once: the portal turns the file backend off and pays nothing for it.
 *
 * 🚨 PRIVACY: entries that used to evaporate on reboot now land in flash. No
 * SSID, password, IP, MAC or device name may ever be written (REQ §13.3).
 *
 * BUG-289: the file append is done by a dedicated writer task, not by the
 * caller. When BUG-193 first landed it, event_log_write() performed the
 * stat()/fopen()/fwrite()/fclose() inline, which quietly re-budgeted the
 * stack of every caller in the firmware — and this is the function AGENTS.md
 * §5 tells you to call from anywhere. Several callers live on 2–4 KB tasks:
 * the esp_event task (2304), the httpd task (4096), "button" (3072),
 * "upd_reboot" (2048).
 *
 * The one that actually went over, caught on the bench:
 *
 *     V (41832) esp_littlefs: Done opening /events.log
 *     Guru Meditation Error: Core  0 panic'ed (Stack protection fault).
 *     Detected in task "sys_evt" at 0x408085bc
 *     Stack pointer: 0x40830940
 *     Stack bounds:  0x40830948 - 0x40831440
 *
 * sys_evt is where every Wi-Fi and IP event handler runs — wifi_manager.c's
 * seven event_log_write() calls included — and it overflowed by EIGHT BYTES
 * opening the log file. That margin is why this read as intermittent rather
 * than fatal: most events fit, and the ones sitting on a slightly deeper
 * lwIP frame did not. Callers now pay a memcpy and a queue send; the
 * filesystem work happens on a task sized for it.
 */

#include "event_log.h"
#include "button_handler.h"
#include "preset_manager.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#if CONFIG_SMARTLAMP_TEST_API
#include <stdlib.h>
#include "esp_system.h"
#include "thermal_manager.h"
#include "lamp_heap_monitor.h"
#include "nvs.h"
#include "lamp_nvs.h"
#include "effects_engine.h"
#endif

/* SP-19: the TEST:* commands that drive the lamp runtime — the thermal
 * manager, presets, the shared button handler and the effects engine's
 * transfer cap — exist only in a firmware that links that runtime. The setup
 * portal links none of it, and its build defines SMARTLAMP_NO_LAMP_RUNTIME
 * for this component. There those commands answer TEST_FAIL instead of
 * pulling the whole runtime (and the ADC driver) into the factory image just
 * to serve them; the portal's own suites never send them. */
#if CONFIG_SMARTLAMP_TEST_API && !defined(SMARTLAMP_NO_LAMP_RUNTIME)
#define EVENT_LOG_RUNTIME_TEST_CMDS 1
#else
#define EVENT_LOG_RUNTIME_TEST_CMDS 0
#endif

#if CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
#include <sys/stat.h>
#include <errno.h>
#endif

static const char *TAG = "event_log";
#define LOG_BUFFER_SIZE 2048

/* One formatted entry. Sized to hold the [H:MM:SS.mmm] [tag] header plus the
 * 128-byte message body the formatter allows. */
#define LOG_LINE_MAX 224

static char s_log_buffer[LOG_BUFFER_SIZE];
static size_t s_log_head = 0;
static size_t s_log_tail = 0;
static bool s_log_full = false;
static SemaphoreHandle_t s_log_mutex = NULL;

#if CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
#define LOG_FILE      "/littlefs/events.log"
#define LOG_FILE_BAK  "/littlefs/events.log.1"
#define LOG_FILE_MAX  16384   /* 16 KB active + 16 KB backup = REQ §13.3's 32 KB */

/* Writer-task stack. LittleFS through VFS and stdio is the expensive part;
 * 4096 is the same figure the serial listener needed once it had to do float
 * printf (see event_log_init), and the filesystem path is heavier than that.
 * FS_WRITER_STACK_WARN is the high-water mark below which the task complains,
 * so the next thing to grow this path says so instead of panicking. */
#define FS_WRITER_STACK       4096
#define FS_WRITER_STACK_WARN  512
#define FS_WRITER_PRIO        2

/* Depth 8 absorbs the bursts this log actually produces — boot milestones, a
 * Wi-Fi transition, an OTA step. Overflow drops the FILE copy only; the RAM
 * ring still has the entry, and /api/log falls back to it. */
#define FS_QUEUE_DEPTH        8

typedef struct {
    uint16_t len;
    char     text[LOG_LINE_MAX];
} log_entry_t;

static bool s_storage_ready = false;
static QueueHandle_t s_file_q = NULL;
/* Guards the files themselves. Deliberately NOT s_log_mutex: a caller of
 * event_log_write() must never wait on a flash write, which is the whole
 * point of BUG-289. Lock order where both are held (attach only) is
 * s_file_mutex then s_log_mutex; the writer takes only s_file_mutex and
 * event_log_write() takes only s_log_mutex, so there is no cycle. */
static SemaphoreHandle_t s_file_mutex = NULL;
static uint32_t s_dropped = 0;

/* Rotate the active log once it passes 16 KB, discarding the previous backup.
 * Caller holds s_file_mutex. */
static void file_check_rotation(void)
{
    struct stat st;
    if (stat(LOG_FILE, &st) == 0 && st.st_size >= LOG_FILE_MAX) {
        remove(LOG_FILE_BAK);
        if (rename(LOG_FILE, LOG_FILE_BAK) != 0) {
            ESP_LOGE(TAG, "Log rotation failed: %s", strerror(errno));
        }
    }
}

/* Append one already-formatted entry to the active log. Caller holds
 * s_file_mutex. A write failure disarms persistence rather than retrying on every
 * subsequent event: a filesystem that has gone away does not come back, and
 * hammering fopen() from every log call would be worse than losing the file
 * sink. The RAM ring is unaffected, and /api/log falls back to it — which is
 * the difference between BUG-281's silent nothing and a visible current-boot
 * log. */
static void file_append(const char *text, size_t len)
{
    if (!s_storage_ready) return;

    file_check_rotation();

    FILE *f = fopen(LOG_FILE, "a");
    if (!f) {
        ESP_LOGE(TAG, "Event log persistence lost (%s) — RAM ring continues",
                 strerror(errno));
        s_storage_ready = false;
        return;
    }
    fwrite(text, 1, len, f);
    fclose(f);
}

/* One drain iteration: take the next queued entry to the filesystem.
 *
 * Split out of the task loop so the host suite can exercise the real writer
 * body without a scheduler — test_event_log_persist.c calls this directly.
 * Returns true if an entry was written. */
static bool file_writer_step(uint32_t wait_ticks)
{
    static log_entry_t entry;   /* static: 226 bytes the task stack keeps */

    if (xQueueReceive(s_file_q, &entry, wait_ticks) != pdTRUE) {
        return false;
    }
    if (xSemaphoreTake(s_file_mutex, portMAX_DELAY) == pdTRUE) {
        file_append(entry.text, entry.len);
        xSemaphoreGive(s_file_mutex);
    }
    return true;
}

/* Drains the queue onto the filesystem. This task exists so that no other
 * task in the firmware has to carry a LittleFS write on its own stack
 * (BUG-289). */
static void file_writer_task(void *arg)
{
    (void)arg;
    for (;;) {
        file_writer_step(portMAX_DELAY);

        /* The margin this task runs on is the thing BUG-289 was about. Say so
         * while there is still stack left to say it with. */
        UBaseType_t headroom = uxTaskGetStackHighWaterMark(NULL);
        if (headroom < FS_WRITER_STACK_WARN) {
            ESP_LOGE(TAG, "Event-log writer stack down to %u bytes — raise "
                          "FS_WRITER_STACK", (unsigned)headroom);
        }
    }
}

/* Hand one formatted entry to the writer. Never blocks: a full queue drops
 * the file copy rather than stalling whichever task happened to log. Caller
 * holds s_log_mutex. */
static void file_enqueue(const char *text, size_t len)
{
    if (!s_storage_ready || !s_file_q) return;
    if (len > LOG_LINE_MAX) len = LOG_LINE_MAX;

    log_entry_t entry;
    entry.len = (uint16_t)len;
    memcpy(entry.text, text, len);

    if (xQueueSend(s_file_q, &entry, 0) != pdTRUE) {
        /* Report the first drop and then every 64th, so a persistent
         * overrun is visible without the report becoming the overrun. */
        if ((s_dropped++ % 64) == 0) {
            ESP_LOGW(TAG, "Event-log file queue full — %lu entr%s dropped "
                          "(RAM ring unaffected)",
                     (unsigned long)s_dropped, s_dropped == 1 ? "y" : "ies");
        }
    }
}
#endif /* CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT */

static void log_write_char(char c)
{
    s_log_buffer[s_log_head] = c;
    s_log_head = (s_log_head + 1) % LOG_BUFFER_SIZE;
    if (s_log_full) {
        s_log_tail = s_log_head;
    } else if (s_log_head == s_log_tail) {
        s_log_full = true;
    }
}

void event_log_write(const char *tag, const char *format, ...)
{
    if (!tag || !format) return;
    if (!s_log_mutex) return;

    if (xSemaphoreTake(s_log_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        // Format timestamp
        int64_t uptime_ms = esp_timer_get_time() / 1000;
        int64_t ms  = uptime_ms % 1000;
        int64_t sec = (uptime_ms / 1000) % 60;
        int64_t min = (uptime_ms / 60000) % 60;
        int64_t hrs = uptime_ms / 3600000;

        /* BUG-193: build the whole entry once, so the RAM ring and the file
         * are byte-identical. They were separate code paths before BUG-10 and
         * drifted in format; one formatter means they cannot again. */
        char line[LOG_LINE_MAX];
        int n = snprintf(line, sizeof(line), "[%ld:%02ld:%02ld.%03ld] [%s] ",
                         (long)hrs, (long)min, (long)sec, (long)ms, tag);
        if (n < 0) n = 0;
        if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;

        va_list args;
        va_start(args, format);
        int m = vsnprintf(line + n, sizeof(line) - n - 1, format, args);
        va_end(args);
        if (m < 0) m = 0;
        /* vsnprintf returns what it WOULD have written — clamp to what fit. */
        if (m > (int)sizeof(line) - n - 2) m = (int)sizeof(line) - n - 2;

        size_t len = (size_t)(n + m);
        line[len++] = '\n';

        for (size_t i = 0; i < len; i++) {
            log_write_char(line[i]);
        }
#if CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
        /* BUG-289: hand off, do not write. See the file header. */
        file_enqueue(line, len);
#endif

        xSemaphoreGive(s_log_mutex);
    } else {
        ESP_LOGE(TAG, "Failed to acquire log mutex");
    }
}

/* Copy the ring out oldest-first, in at most two contiguous spans. Caller
 * holds the mutex. */
static void ram_stream_locked(event_log_sink_fn sink, void *ctx)
{
    if (!sink) return;
    size_t count = s_log_full ? LOG_BUFFER_SIZE : s_log_head;
    if (count == 0) return;

    size_t first = LOG_BUFFER_SIZE - s_log_tail;
    if (first > count) first = count;
    sink(ctx, &s_log_buffer[s_log_tail], first);
    if (count > first) {
        sink(ctx, &s_log_buffer[0], count - first);
    }
}

typedef struct {
    char  *buf;
    size_t len;
} ram_copy_t;

static void copy_sink(void *ctx, const char *chunk, size_t len)
{
    ram_copy_t *c = (ram_copy_t *)ctx;
    memcpy(c->buf + c->len, chunk, len);
    c->len += len;
}

void event_log_read_ram(event_log_sink_fn sink, void *ctx)
{
    if (!sink || !s_log_mutex) return;

    /* SH-13: snapshot the ring under the mutex and stream the copy after
     * releasing it. The sinks are an HTTP socket and USB serial, either of
     * which can block; event_log_write() gives up on the mutex after 100 ms
     * and drops the entry, so a slow reader used to cost concurrent events.
     * The copy is on the heap — /api/log runs on the httpd task's stack. */
    ram_copy_t copy = { .buf = malloc(LOG_BUFFER_SIZE), .len = 0 };
    if (xSemaphoreTake(s_log_mutex, pdMS_TO_TICKS(100)) != pdTRUE) {
        free(copy.buf);
        return;
    }
    if (!copy.buf) {
        /* No 2 KB to spare: stream under the mutex as before. */
        ram_stream_locked(sink, ctx);
        xSemaphoreGive(s_log_mutex);
        return;
    }
    ram_stream_locked(copy_sink, &copy);
    xSemaphoreGive(s_log_mutex);

    if (copy.len > 0) {
        sink(ctx, copy.buf, copy.len);
    }
    free(copy.buf);
}

#if CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
static void stream_file(const char *path, event_log_sink_fn sink, void *ctx)
{
    FILE *f = fopen(path, "r");
    if (!f) return;  /* absent is normal — no backup until the first rotation */
    char buf[256];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) {
        sink(ctx, buf, got);
    }
    fclose(f);
}
#endif

void event_log_read_persisted(event_log_sink_fn sink, void *ctx)
{
    if (!sink) return;
#if CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
    if (!s_storage_ready || !s_file_mutex) return;
    /* Hold the file mutex: a rotation landing between the two streams below
     * would otherwise serve the same 16 KB twice, or skip it. */
    if (xSemaphoreTake(s_file_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) return;
    /* Backup first — it holds the older half. */
    stream_file(LOG_FILE_BAK, sink, ctx);
    stream_file(LOG_FILE, sink, ctx);
    xSemaphoreGive(s_file_mutex);
#else
    (void)ctx;
#endif
}

bool event_log_storage_active(void)
{
#if CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
    return s_storage_ready;
#else
    return false;
#endif
}

#if CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
/* Flush sink used once at attach, to carry pre-mount entries into the file. */
static void flush_to_file(void *ctx, const char *chunk, size_t len)
{
    FILE *f = (FILE *)ctx;
    fwrite(chunk, 1, len, f);
}
#endif

esp_err_t event_log_attach_storage(void)
{
#if !CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!s_log_mutex) return ESP_ERR_INVALID_STATE;
    if (s_storage_ready) return ESP_OK;   /* idempotent — no duplicate flush */

    if (!s_file_mutex) {
        s_file_mutex = xSemaphoreCreateMutex();
        if (!s_file_mutex) {
            ESP_LOGE(TAG, "No file mutex — event log stays RAM-only");
            return ESP_FAIL;
        }
    }

    /* This one flush IS synchronous, and deliberately: it runs once, from
     * app_main, on a task that has just finished mounting littlefs and
     * loading every preset — so it is already proven to carry this path. The
     * queue is empty until s_storage_ready goes true at the end, so the
     * writer cannot be interleaving with it. */
    if (xSemaphoreTake(s_file_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        return ESP_FAIL;
    }
    if (xSemaphoreTake(s_log_mutex, pdMS_TO_TICKS(1000)) != pdTRUE) {
        xSemaphoreGive(s_file_mutex);
        return ESP_FAIL;
    }

    file_check_rotation();
    FILE *f = fopen(LOG_FILE, "a");
    if (!f) {
        /* Not fatal, and not silent: BUG-281's failure mode was precisely a
         * write path that no-oped without ever saying so. */
        ESP_LOGE(TAG, "Cannot open %s (%s) — event log stays RAM-only",
                 LOG_FILE, strerror(errno));
        xSemaphoreGive(s_log_mutex);
        xSemaphoreGive(s_file_mutex);
        return ESP_FAIL;
    }

    /* Stand the writer up only once the file is known to open (SH-13: a
     * failed open used to strand its queue and 4 KB task for the life of the
     * boot), and before the flush, so a failure here leaves nothing written
     * that a retry would write again. If either half fails, persistence stays
     * disarmed: a synchronous fallback is exactly the behaviour BUG-289
     * exists to remove, so there isn't one. */
    if (!s_file_q) {
        s_file_q = xQueueCreate(FS_QUEUE_DEPTH, sizeof(log_entry_t));
        if (!s_file_q) {
            ESP_LOGE(TAG, "No file queue — event log stays RAM-only");
        } else if (xTaskCreate(file_writer_task, "evtlog_fs", FS_WRITER_STACK,
                               NULL, FS_WRITER_PRIO, NULL) != pdPASS) {
            vQueueDelete(s_file_q);
            s_file_q = NULL;
            ESP_LOGE(TAG, "No writer task — event log stays RAM-only");
        }
        if (!s_file_q) {
            fclose(f);
            xSemaphoreGive(s_log_mutex);
            xSemaphoreGive(s_file_mutex);
            return ESP_FAIL;
        }
    }

    /* Everything logged before the filesystem was mounted — boot
     * milestones, early Wi-Fi events — lands in the file now. */
    ram_stream_locked(flush_to_file, f);
    fclose(f);

    s_storage_ready = true;
    ESP_LOGI(TAG, "Event log persistence armed (%s)", LOG_FILE);

    xSemaphoreGive(s_log_mutex);
    xSemaphoreGive(s_file_mutex);
    event_log_write("log", "Persistent event log armed");
    return ESP_OK;
#endif
}

/* Sink that writes straight to serial. */
static void serial_sink(void *ctx, const char *chunk, size_t len)
{
    (void)ctx;
    fwrite(chunk, 1, len, stdout);
}

void event_log_dump_to_serial(void)
{
    if (!s_log_mutex) return;

    printf("\n========== START EVENT LOG DUMP ==========\n");
    event_log_read_ram(serial_sink, NULL);
    printf("========== END EVENT LOG DUMP ==========\n\n");
}

void event_log_dump_all_to_serial(void)
{
    printf("\n========== START EVENT LOG DUMP (ALL) ==========\n");
    if (event_log_storage_active()) {
        /* The persisted file already contains this boot's entries (flushed at
         * attach, appended since), so it is the complete history on its own.
         * Timestamps restart at each boot boundary — the ORDER is
         * chronological, the numbers are not monotonic. */
        event_log_read_persisted(serial_sink, NULL);
    } else {
        printf("(no persistent log — showing this boot only)\n");
        event_log_read_ram(serial_sink, NULL);
    }
    printf("========== END EVENT LOG DUMP (ALL) ==========\n\n");
}

/* Execute one classified console command. TEST:* execution is compiled in
 * only for CONFIG_SMARTLAMP_TEST_API builds (BUG-137) — production builds
 * recognise but silently ignore the family. */
#if CONFIG_SMARTLAMP_TEST_API
/* BUG-26: the deliberate panic behind TEST:CRASH. Its own task, not the
 * listener: the reply has to leave the console before the panic handler
 * takes the CPU, and the listener would otherwise be the crashed task in
 * the dump — a stack with nothing in it but this command. 500 ms is long
 * enough for the TEST_OK line to drain over USB-serial-JTAG.
 *
 * 4096 bytes of stack, not the 2048 a task this small would normally get:
 * with CONFIG_ESP_COREDUMP_STACK_SIZE=0 the dump is written ON the crashed
 * task's stack, and the option's help asks for 1300-1800 bytes of headroom
 * for that. A dump that overflowed its own stack would prove nothing. */
#define TEST_CRASH_DELAY_MS 500
#define TEST_CRASH_STACK    4096

static void test_crash_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(TEST_CRASH_DELAY_MS));
    ESP_LOGE(TAG, "TEST:CRASH — deliberate abort (BUG-26)");
    abort();
}
#endif

static void execute_serial_command(event_log_cmd_t cmd, float set_temp_arg)
{
    switch (cmd) {
    case EVENT_LOG_CMD_DUMP_LOG:
        ESP_LOGI(TAG, "Received DUMP_LOG command");
        event_log_dump_to_serial();
        break;
    case EVENT_LOG_CMD_DUMP_LOG_ALL:
        ESP_LOGI(TAG, "Received DUMP_LOG_ALL command");
        event_log_dump_all_to_serial();
        break;
#if EVENT_LOG_RUNTIME_TEST_CMDS
    case EVENT_LOG_CMD_TEST_GET_THERMAL:
        printf("TEST_THERMAL cap=%u temp=%.1f faulted=%d throttling=%d profile=%s\n",
               (unsigned int)thermal_manager_get_cap_pct(),
               (double)thermal_manager_get_temp(),
               (int)thermal_manager_is_faulted(),
               (int)thermal_manager_is_throttling(),
               thermal_manager_is_high_temp_profile() ? "high-temp" : "pla");
        break;
    case EVENT_LOG_CMD_TEST_SET_TEMP:
        thermal_manager_set_mock_temp(set_temp_arg);
        printf("TEST_OK\n");
        break;
    case EVENT_LOG_CMD_TEST_CLEAR_TEMP:
        thermal_manager_clear_mock_temp();
        printf("TEST_OK\n");
        break;
    case EVENT_LOG_CMD_TEST_SET_ADC_MV:
        thermal_manager_set_mock_adc_mv((int)set_temp_arg);
        printf("TEST_OK\n");
        break;
    case EVENT_LOG_CMD_TEST_CLEAR_ADC:
        thermal_manager_clear_mock_adc();
        printf("TEST_OK\n");
        break;
    case EVENT_LOG_CMD_TEST_TRUNCATE_PRESET:
        /* BUG-236: corrupt a slot on purpose so the boot self-heal can be
         * asserted rather than waited for. */
        if (preset_manager_truncate_for_test((uint8_t)set_temp_arg) == ESP_OK) {
            printf("TEST_OK\n");
        } else {
            printf("TEST_FAIL\n");
        }
        break;
    case EVENT_LOG_CMD_TEST_BUTTON:
        /* BUG-166: drive the shared gesture state machine from the console.
         * The hold is clamped inside button_handler_sim_press() — a serial
         * command must never be able to factory-reset a bench board. */
        button_handler_sim_press((uint32_t)set_temp_arg);
        printf("TEST_OK\n");
        break;
    case EVENT_LOG_CMD_TEST_GET_XFER_CAP:
        /* BUG-18: 1.00 = no active transfer; ≤0.20 while an OTA streams. */
        printf("TEST_XFER_CAP cap=%.2f\n",
               (double)effects_engine_get_transfer_cap());
        break;
#elif CONFIG_SMARTLAMP_TEST_API
    case EVENT_LOG_CMD_TEST_GET_THERMAL:
    case EVENT_LOG_CMD_TEST_SET_TEMP:
    case EVENT_LOG_CMD_TEST_CLEAR_TEMP:
    case EVENT_LOG_CMD_TEST_SET_ADC_MV:
    case EVENT_LOG_CMD_TEST_CLEAR_ADC:
    case EVENT_LOG_CMD_TEST_TRUNCATE_PRESET:
    case EVENT_LOG_CMD_TEST_BUTTON:
    case EVENT_LOG_CMD_TEST_GET_XFER_CAP:
        /* No lamp runtime in this firmware: an answer, not a silent timeout. */
        printf("TEST_FAIL\n");
        break;
#endif
#if CONFIG_SMARTLAMP_TEST_API
    case EVENT_LOG_CMD_TEST_GET_HEAP:
        /* free= is a live reading (the soaks trend it); low= is the heap
         * monitor's own state, which is the only thing that says whether a
         * 'Low heap warning' line was written (BUG-369). */
        printf("TEST_HEAP free=%u low=%d\n",
               (unsigned int)esp_get_free_heap_size(),
               lamp_heap_monitor_is_low() ? 1 : 0);
        break;
    case EVENT_LOG_CMD_TEST_ALLOC_HEAP:
        /* BUG-28 / GAP-39: pin heap so the low-heap warning can be driven.
         * The reply carries the sample the monitor took after the pin and
         * whether it tripped — the number the warning decision was made on,
         * not a later reading (BUG-369). */
        if (lamp_heap_monitor_test_alloc((size_t)set_temp_arg)) {
            printf("TEST_OK free=%u low=%d\n",
                   (unsigned int)lamp_heap_monitor_last_free(),
                   lamp_heap_monitor_is_low() ? 1 : 0);
        } else {
            printf("TEST_FAIL\n");
        }
        break;
    case EVENT_LOG_CMD_TEST_FREE_HEAP:
        lamp_heap_monitor_test_free();
        printf("TEST_OK free=%u low=%d\n",
               (unsigned int)lamp_heap_monitor_last_free(),
               lamp_heap_monitor_is_low() ? 1 : 0);
        break;
    case EVENT_LOG_CMD_TEST_SET_PWR_ON_RAW: {
        /* BUG-294 / BUG-246: seed the canonical power-on key with a raw,
         * possibly out-of-range byte (e.g. 255), so CW-13i can prove
         * /api/config clamps whatever it finds into its 0/1/2 contract. */
        nvs_handle_t h;
        if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h) == ESP_OK &&
            nvs_set_u8(h, NVS_KEY_BOOT_POWER, (uint8_t)set_temp_arg) == ESP_OK &&
            nvs_commit(h) == ESP_OK) {
            nvs_close(h);
            printf("TEST_OK\n");
        } else {
            printf("TEST_FAIL\n");
        }
        break;
    }
    case EVENT_LOG_CMD_TEST_CRASH:
        /* BUG-26: reply first, then crash from a task of its own — see
         * test_crash_task(). A failed task creation is a TEST_FAIL, not a
         * silent no-crash the bench would wait out. */
        if (xTaskCreate(test_crash_task, "test_crash", TEST_CRASH_STACK, NULL, 5, NULL)
                == pdPASS) {
            printf("TEST_OK\n");
        } else {
            printf("TEST_FAIL\n");
        }
        fflush(stdout);
        break;
#endif
    default:
        (void)set_temp_arg;
        break;
    }
}

/* BUG-157: registered by the USB Serial API so JSON frames reach it without a
 * second reader on stdin. NULL in every other firmware. */
static event_log_line_sink_fn s_line_sink = NULL;

void event_log_set_line_sink(event_log_line_sink_fn sink)
{
    s_line_sink = sink;
}

#if CONFIG_SMARTLAMP_TEST_API
static event_log_test_cmd_sink_fn s_test_cmd_sink = NULL;

void event_log_set_test_cmd_sink(event_log_test_cmd_sink_fn sink)
{
    s_test_cmd_sink = sink;
}
#endif

/* Only the USB API needs long lines; the setup portal is at ~93 % of its
 * partition and must not pay for a buffer it never fills. */
#if CONFIG_SMARTLAMP_ENABLE_USB_API
#define SERIAL_LINE_MAX CONFIG_SMARTLAMP_USB_API_MAX_LINE
#else
#define SERIAL_LINE_MAX 128
#endif

static void dispatch_serial_line(const char *line, bool truncated)
{
    /* A '{' line is an API frame, not a console command. With no sink
     * registered — setup-portal, zigbee — it is dropped, which is exactly
     * what happened before the sink existed. A sink that declines it lets the
     * parser have it. */
    if (event_log_line_is_json(line)) {
        if (s_line_sink == NULL || s_line_sink(line, truncated)) {
            return;
        }
    }

#if CONFIG_SMARTLAMP_TEST_API
    if (!truncated && s_test_cmd_sink != NULL && s_test_cmd_sink(line)) {
        return;
    }
#endif

    float set_temp_arg = 0.0f;
    execute_serial_command(event_log_parse_command(line, &set_temp_arg),
                           set_temp_arg);
}

static void serial_listen_task(void *arg)
{
    static char line[SERIAL_LINE_MAX];
    int pos = 0;
    bool overflow = false;

    ESP_LOGI(TAG, "Serial listener task started (waiting for DUMP_LOG)");

    while (1) {
        int c = fgetc(stdin);
        if (c != EOF) {
            if (c == '\n' || c == '\r') {
                line[pos] = '\0';
                if (pos > 0) {
                    dispatch_serial_line(line, overflow);
                }
                pos = 0;
                overflow = false;
            } else if (pos < (int)sizeof(line) - 1) {
                line[pos++] = (char)c;
            } else {
                /* Past the buffer: keep the prefix, drop the rest, and tell
                 * the sink so it can answer "Line too long" instead of
                 * silently parsing a truncated request. Discarding to the
                 * newline is what puts the stream back in sync. */
                overflow = true;
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

esp_err_t event_log_init(void)
{
    s_log_mutex = xSemaphoreCreateMutex();
    if (!s_log_mutex) {
        return ESP_FAIL;
    }

    s_log_head = 0;
    s_log_tail = 0;
    s_log_full = false;

    // Start background task to listen for WebSerial commands
    /* 4096: float printf (TEST:GET_THERMAL's %.1f) needs more stack than the
     * DUMP_LOG-only listener did — 3072 hit the stack guard (Guru Meditation,
     * caught on hardware while bringing up the BUG-137 hooks).
     *
     * +2048 where the log is persisted (BUG-289): DUMP_LOG_ALL streams the
     * file off littlefs on this task, and that read has to stay synchronous.
     * Builds with persistence off — the setup portal — pay nothing. */
#if CONFIG_SMARTLAMP_ENABLE_USB_API
    /* BUG-157: this task now also parses JSON, dispatches into the API core
     * and serialises responses — the same work the httpd task does, so it
     * gets the same stack (web_server.c) and a priority that keeps request
     * latency off the bottom of the scheduler. */
    const uint32_t listen_stack = 8192;
    const unsigned listen_prio = tskIDLE_PRIORITY + 5;
#else
#if CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT
    const uint32_t listen_stack = 6144;
#else
    const uint32_t listen_stack = 4096;
#endif
    const unsigned listen_prio = 1;
#endif
    xTaskCreate(serial_listen_task, "serial_listen", listen_stack, NULL,
                listen_prio, NULL);

    return ESP_OK;
}
