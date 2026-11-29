// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Persistent event log writer for the ESPHome build
 * (BUG-140, SH-19)
 *
 * The one implementation behind both entry points on this build:
 *   - event_log_write() from firmware/shared/include/event_log.h, which the
 *     shared modules pulled in by the YAML `includes:` list call
 *     (lamp_boot_validate.c, lamp_heap_monitor.c, lamp_reset_reason.c,
 *     lamp_nvs_migrate.c). The C firmwares link event_log.c; ESPHome cannot
 *     — it needs Kconfig options this build has no Kconfig for, the
 *     button/preset modules, and a stdin listener that would fight ESPHome's
 *     own serial — so this file stands in for it.
 *   - esphome_event_log_write() in lamp_event_log_helper.h, for lambdas.
 * Both write /littlefs/events.log in the [H:MM:SS.mmm] [tag] format the C
 * firmwares use.
 *
 * SH-19: this used to stat()/rename()/fopen()/fprintf() inline on whichever
 * task logged, with no lock — the BUG-289 hazard event_log.c was redesigned
 * to remove. Callers here include heap_mon (a 3072-byte stack), the
 * boot_validate task, and the logger.on_message bridge, which runs on any
 * task that logs an error. Two tasks could also rotate the file at once.
 * Now it is event_log.c's design:
 *   - The caller formats one line on its own stack (LOG_LINE_MAX bytes, the
 *     figure event_log.c budgets) and sends it to a queue without waiting.
 *     It never touches the filesystem and never waits on a flash write, so
 *     loopTask cannot stall on a log call. A full queue, or a writer that
 *     never started, drops the line and counts it; the dump reports the
 *     count.
 *   - A writer task with a stack sized for LittleFS appends and rotates.
 *   - The file mutex serialises the writer against the dump, and is held
 *     whenever a line leaves the queue: the writer peeks, locks, then
 *     drains, so the dump (which drains first, under the same lock) always
 *     prints every line queued before it was pressed.
 * This function must not log: it runs inside the logger's on_message
 * callback, where a log call would recurse.
 *
 * Not here (EH-12 item 2): event_log.c's 2 KB RAM ring for a filesystem that
 * failed to mount. A failed mount still drops lines, as it always has on
 * this build; on_boot and the dump both say the log is unavailable.
 *
 * 🚨 PRIVACY: Never pass SSIDs, passwords, device names, or IP addresses.
 */

#include "event_log.h"

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

#define LAMP_LOG_FILE      "/littlefs/events.log"
#define LAMP_LOG_FILE_BAK  "/littlefs/events.log.1"
#define LAMP_MAX_LOG_SIZE  16384 /* 16 KB rotation — matches lamp_event_log_helper.h
                                  * and event_log.c's LOG_FILE_MAX */

/* event_log.c's figures (BUG-289): the line budget a caller pays, the writer's
 * stack, its priority, and a queue deep enough for a boot's burst of lines. */
#define LOG_LINE_MAX       224
#define WRITER_STACK       4096
#define WRITER_PRIO        2
#define QUEUE_DEPTH        8

typedef struct {
    uint16_t len;
    char     text[LOG_LINE_MAX];
} log_entry_t;

static SemaphoreHandle_t s_file_mutex = NULL;
static QueueHandle_t     s_queue      = NULL;
static uint32_t          s_dropped    = 0;   /* __atomic only: any task drops */

/* Every line that never reached the queue, whatever the reason. Callers run
 * on several tasks at once, so a plain ++ could lose a count. */
static void count_drop(void)
{
    __atomic_fetch_add(&s_dropped, 1, __ATOMIC_RELAXED);
}

/* Caller holds s_file_mutex. A missing filesystem makes fopen() fail and the
 * line is skipped — the policy this build has always had. */
static void file_append_locked(const char *text, size_t len)
{
    struct stat st;
    if (stat(LAMP_LOG_FILE, &st) == 0 && st.st_size >= (int)LAMP_MAX_LOG_SIZE) {
        remove(LAMP_LOG_FILE_BAK);
        rename(LAMP_LOG_FILE, LAMP_LOG_FILE_BAK);
    }

    FILE *f = fopen(LAMP_LOG_FILE, "a");
    if (!f) return; /* not mounted — silently skip */
    fwrite(text, 1, len, f);
    fclose(f);
}

/* Caller holds s_file_mutex. */
static void drain_locked(void)
{
    static log_entry_t entry;   /* static: off the stack of whoever drains */
    while (xQueueReceive(s_queue, &entry, 0) == pdTRUE) {
        file_append_locked(entry.text, entry.len);
    }
}

static void writer_task(void *arg)
{
    (void)arg;
    log_entry_t peeked;
    for (;;) {
        if (xQueuePeek(s_queue, &peeked, portMAX_DELAY) != pdTRUE) continue;
        if (xSemaphoreTake(s_file_mutex, portMAX_DELAY) == pdTRUE) {
            drain_locked();
            xSemaphoreGive(s_file_mutex);
        }
    }
}

/* Lazily create the mutex, queue and writer, exactly once. The first write
 * happens on loopTask during setup, before any other writer exists, but a
 * compare-and-swap on a static flag keeps a racing second caller from
 * creating a second set. A caller that loses the race drops its line rather
 * than waiting. */
static bool ensure_started(void)
{
    static volatile int s_state = 0;   /* 0 = not started, 1 = starting, 2 = ready */
    if (__atomic_load_n(&s_state, __ATOMIC_ACQUIRE) == 2) return true;

    int expected = 0;
    if (!__atomic_compare_exchange_n(&s_state, &expected, 1, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        return __atomic_load_n(&s_state, __ATOMIC_ACQUIRE) == 2;
    }

    /* A retry after a failed start reuses what that start built. */
    if (!s_file_mutex) s_file_mutex = xSemaphoreCreateMutex();
    if (!s_queue)      s_queue      = xQueueCreate(QUEUE_DEPTH, sizeof(log_entry_t));
    if (!s_file_mutex || !s_queue ||
        xTaskCreate(writer_task, "eh_evtlog", WRITER_STACK, NULL,
                    WRITER_PRIO, NULL) != pdPASS) {
        /* Out of memory at boot: leave the log off; the next line retries. */
        __atomic_store_n(&s_state, 0, __ATOMIC_RELEASE);
        return false;
    }
    __atomic_store_n(&s_state, 2, __ATOMIC_RELEASE);
    return true;
}

void esphome_event_log_write_v(const char *tag, const char *format, va_list args)
{
    if (!tag || !format) return;
    if (!ensure_started()) {
        /* The writer is not up (out of memory at boot, or a second caller
         * raced the first one's start): the line is lost, so it counts. */
        count_drop();
        return;
    }

    int64_t uptime_ms = esp_timer_get_time() / 1000;
    int64_t ms  = uptime_ms % 1000;
    int64_t sec = (uptime_ms / 1000) % 60;
    int64_t min = (uptime_ms / 60000) % 60;
    int64_t hrs = uptime_ms / 3600000;

    log_entry_t entry;
    int n = snprintf(entry.text, sizeof(entry.text), "[%lld:%02lld:%02lld.%03lld] [%s] ",
                     (long long)hrs, (long long)min, (long long)sec,
                     (long long)ms, tag);
    if (n < 0) n = 0;
    if (n > (int)sizeof(entry.text) - 2) n = (int)sizeof(entry.text) - 2;

    int m = vsnprintf(entry.text + n, sizeof(entry.text) - n - 1, format, args);
    if (m < 0) m = 0;
    /* vsnprintf returns what it WOULD have written — clamp to what fit. */
    if (m > (int)sizeof(entry.text) - n - 2) m = (int)sizeof(entry.text) - n - 2;

    size_t len = (size_t)(n + m);
    entry.text[len++] = '\n';
    entry.len = (uint16_t)len;

    if (xQueueSend(s_queue, &entry, 0) != pdTRUE) {
        count_drop();
    }
}

void event_log_write(const char *tag, const char *format, ...)
{
    if (!tag || !format) return;
    va_list args;
    va_start(args, format);
    esphome_event_log_write_v(tag, format, args);
    va_end(args);
}

bool esphome_event_log_flush_and_lock(void)
{
    if (!ensure_started()) return false;
    /* The writer holds the lock only for the lines it is appending. */
    if (xSemaphoreTake(s_file_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) return false;
    drain_locked();
    return true;
}

void esphome_event_log_unlock(void)
{
    if (s_file_mutex) xSemaphoreGive(s_file_mutex);
}

uint32_t esphome_event_log_dropped(void)
{
    return __atomic_load_n(&s_dropped, __ATOMIC_RELAXED);
}
