// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — ESPHome Persistent Event Log Helper
 *
 * Provides esphome_event_log_write() for use in ESPHome lambdas.
 * Writes to the same /littlefs/events.log file as the C firmwares,
 * using the same [H:MM:SS.mmm] [TAG] format, so logs form a
 * continuous cross-firmware diagnostic timeline.
 *
 * 🚨 PRIVACY: Never pass SSIDs, passwords, device names, or IP addresses.
 *
 * Usage in YAML lambda:
 *   esphome_event_log_write("wifi", "STA Connected (RSSI: %d)", rssi);
 *
 * BUG-281: ESPHome's ESP-IDF framework does NOT mount LittleFS on its own —
 * an earlier version of this comment said it did, and every write here was
 * a silent no-op on every board as a result. The `lamp_littlefs` external
 * component (components/lamp_littlefs) mounts the partition at BUS + 200,
 * before any component that writes. A write that still finds no filesystem
 * is skipped without logging (this helper is called from inside the logger's
 * on_message bridge, where a log call would recurse); on_boot reports the
 * unavailable state once, and the dump names it explicitly.
 */

#pragma once

// /littlefs/ is reached through standard POSIX file I/O via the ESP-IDF VFS
// layer once lamp_littlefs has registered it; esp_littlefs.h is only needed
// for the mount query.
#include "esp_littlefs.h"
#include "event_log.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif
// lamp_event_log_shim.c (SH-19): the queue-backed writer behind both
// esphome_event_log_write() and the shared modules' event_log_write().
void esphome_event_log_write_v(const char *tag, const char *format, va_list args);
bool esphome_event_log_flush_and_lock(void);
void esphome_event_log_unlock(void);
uint32_t esphome_event_log_dropped(void);
#ifdef __cplusplus
}
#endif

// Anonymous namespace avoids ODR violations when ESPHome includes this
// header in multiple compilation units (each TU gets its own copy).
namespace {
    constexpr const char *LAMP_LOG_FILE     = "/littlefs/events.log";
    constexpr const char *LAMP_LOG_FILE_BAK = "/littlefs/events.log.1";
    constexpr const char *LAMP_LOG_PARTITION = "littlefs";
    constexpr size_t      LAMP_MAX_LOG_SIZE = 16384; // 16 KB
}

/**
 * True when the LittleFS partition the log lives on is mounted (BUG-281).
 * Cheap: a registry lookup, no filesystem access.
 */
inline bool esphome_event_log_available(void)
{
    return esp_littlefs_mounted(LAMP_LOG_PARTITION);
}

/**
 * Write a formatted event entry to the persistent LittleFS log.
 * Identical format to the C firmwares: [H:MM:SS.mmm] [tag] message\n
 *
 * SH-19: formats on the caller's stack and queues the line for the writer
 * task in lamp_event_log_shim.c — no filesystem work and no wait here, so a
 * call from loopTask or a small task stack costs one line and a queue send.
 */
inline void esphome_event_log_write(const char *tag, const char *format, ...)
{
    if (!tag || !format) return;

    va_list args;
    va_start(args, format);
    esphome_event_log_write_v(tag, format, args);
    va_end(args);
}

/**
 * Dump the full persistent event log to serial console.
 * Called from the "Dump Event Log" HA button. Every line queued before the
 * press is written first, under the writer's lock, so it is in this dump.
 */
inline void esphome_event_log_dump(void)
{
    bool locked = esphome_event_log_flush_and_lock();

    printf("\n========== START EVENT LOG DUMP ==========\n");

    if (!esphome_event_log_available()) {
        // BUG-281: say why, rather than the ambiguous "(No active log found)".
        printf("(LittleFS not mounted — event log unavailable)\n");
    }

    // Backup log first (oldest events)
    FILE *f_bak = fopen(LAMP_LOG_FILE_BAK, "r");
    if (f_bak) {
        char buf[128];
        while (fgets(buf, sizeof(buf), f_bak) != NULL) {
            printf("%s", buf);
        }
        fclose(f_bak);
    }

    // Active log
    FILE *f = fopen(LAMP_LOG_FILE, "r");
    if (f) {
        char buf[128];
        while (fgets(buf, sizeof(buf), f) != NULL) {
            printf("%s", buf);
        }
        fclose(f);
    } else {
        printf("(No active log found)\n");
    }

    uint32_t dropped = esphome_event_log_dropped();
    if (dropped > 0) {
        // The writer's queue was full or the writer never started; those
        // lines never reached the file.
        printf("(%lu event-log line(s) dropped this boot: writer queue full or not started)\n",
               (unsigned long)dropped);
    }

    printf("========== END EVENT LOG DUMP ==========\n\n");

    if (locked) {
        esphome_event_log_unlock();
    }
}
