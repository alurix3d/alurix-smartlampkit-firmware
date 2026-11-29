// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#include <stddef.h>
#include <stdbool.h>

/**
 * @brief Initialize the event logging system.
 *
 * Sets up the in-RAM ring buffer and starts the serial listener task.
 *
 * BUG-193: this does NOT mount LittleFS, and never did after BUG-10 — the
 * docstring here claimed it for over a year while the implementation was
 * RAM-only. Persistence is opt-in and is armed separately by
 * event_log_attach_storage(), once whoever owns the filesystem has mounted it.
 *
 * @return ESP_OK on success
 */
esp_err_t event_log_init(void);

/**
 * @brief Arm file-backed persistence (CONFIG_SMARTLAMP_EVENT_LOG_PERSISTENT).
 *
 * Call AFTER the littlefs partition is mounted — on custom-wifi and zigbee
 * that is preset_manager_init(). Everything the RAM ring has accumulated since
 * boot is flushed to the file, so boot milestones written before the mount are
 * not lost, and subsequent writes go to both sinks.
 *
 * Idempotent: a second call is a no-op rather than a duplicate flush.
 *
 * @return ESP_OK if persistence is active,
 *         ESP_ERR_NOT_SUPPORTED if the build has it compiled out,
 *         ESP_FAIL if the log file could not be opened (the RAM ring keeps
 *         working — a failure here is never fatal).
 */
esp_err_t event_log_attach_storage(void);

/** @brief True when writes are reaching the file, not just RAM. */
bool event_log_storage_active(void);

/**
 * @brief Write an event to the log.
 *
 * Always appends to the in-RAM ring. When persistence is armed, the same
 * bytes are queued for a writer task that appends them to
 * /littlefs/events.log, rotating to events.log.1 past 16 KB.
 *
 * Safe to call from any task. BUG-289: this function does no filesystem I/O
 * of its own — it costs a formatted line on the caller's stack (224 bytes)
 * plus a queue send, and never blocks on flash. It did write inline when
 * BUG-193 landed, which overflowed the 2304-byte esp_event task ("sys_evt")
 * from a Wi-Fi handler, by eight bytes, opening the log file. If the writer's
 * queue is full the file copy is dropped; the RAM ring, and so GET /api/log's
 * fallback, is unaffected.
 *
 * 🚨 PRIVACY CRITICAL: Never pass Personally Identifiable Information (SSIDs,
 * passwords, IP addresses, MAC addresses, device names) to this function.
 * Diagnostic values — disconnect reason codes, RSSI, channel numbers, firmware
 * versions — are permitted (REQ §13.3). Persistence makes this rule matter
 * more, not less: what used to evaporate on reboot now lands in flash.
 *
 * @param tag    The component tag (e.g., "wifi", "ota", "boot")
 * @param format Printf-style format string
 * @param ...    Format arguments
 */
void event_log_write(const char *tag, const char *format, ...);

/**
 * @brief Sink for streaming log content out without a large intermediate copy.
 *
 * @param ctx   Caller context, passed through untouched.
 * @param chunk Bytes to consume. NOT NUL-terminated — honour @p len.
 * @param len   Number of valid bytes in @p chunk.
 */
typedef void (*event_log_sink_fn)(void *ctx, const char *chunk, size_t len);

/**
 * @brief Stream the in-RAM ring (this boot only) to a sink, oldest first.
 *
 * Used by GET /api/log so the endpoint has something real to serve when
 * persistence is off or the filesystem is unavailable — the failure mode
 * behind BUG-281, where a dead filesystem made every write a silent no-op and
 * the only symptom was an empty log.
 */
void event_log_read_ram(event_log_sink_fn sink, void *ctx);

/**
 * @brief Stream the persisted log (backup then active) to a sink.
 *
 * Spans reboots and firmware switches. Emits nothing when persistence is not
 * active. Note that timestamps are uptime-relative, so they restart at each
 * boot boundary — the sequence is chronological, the numbers are not monotonic.
 */
void event_log_read_persisted(event_log_sink_fn sink, void *ctx);

/**
 * @brief Sink for JSON frames arriving on the serial console (BUG-157).
 *
 * The console listener owns stdin for every firmware that has one. Rather
 * than adding a second reader — which would race it, and would still pay the
 * poll interval — a firmware that wants JSON lines registers one of these.
 *
 * @param line       The received line, NUL-terminated, never NULL. Leading
 *                   whitespace is preserved.
 * @param truncated  The line exceeded the listener's buffer; @p line holds
 *                   the prefix and the remainder has already been discarded
 *                   up to the newline, so the stream is back in sync.
 * @return true if the sink consumed the line; false to fall through to the
 *         legacy command parser.
 */
typedef bool (*event_log_line_sink_fn)(const char *line, bool truncated);

/**
 * @brief Route console lines that look like JSON to @p sink.
 *
 * A line whose first non-blank byte is '{' goes to the sink; everything else
 * goes to event_log_parse_command() exactly as before. With no sink
 * registered — setup-portal, zigbee — a '{' line is ignored, which is also
 * what happened before this existed.
 *
 * Pass NULL to unregister.
 */
void event_log_set_line_sink(event_log_line_sink_fn sink);

/**
 * @brief True when a console line should go to the line sink, not the parser.
 *
 * Pure classification, kept beside event_log_parse_command() so both routing
 * rules are provable on the host (test_event_log_cmds.c).
 */
bool event_log_line_is_json(const char *line);

/**
 * @brief Firmware-specific `TEST:*` serial command sink (BUG-463).
 *
 * Defined ONLY when `CONFIG_SMARTLAMP_TEST_API` is enabled (compiled out of
 * production builds completely, so `setup-portal` and shipped images emit zero
 * code or data for it). Invoked for non-truncated, non-JSON console lines
 * before the shared `event_log_parse_command()` switch. Returns true when
 * handled.
 */
typedef bool (*event_log_test_cmd_sink_fn)(const char *line);
void event_log_set_test_cmd_sink(event_log_test_cmd_sink_fn sink);

/**
 * @brief Dump this boot's RAM ring to standard output (serial).
 *
 * Deliberately NOT the persisted history: DUMP_LOG is a live-debugging surface
 * whose per-boot timestamp monotonicity the device suites rely on. Use
 * DUMP_LOG_ALL for the full cross-boot history.
 */
void event_log_dump_to_serial(void);

/**
 * @brief Dump the persisted log, then this boot's RAM ring, to serial.
 *
 * REQ §13.3's extraction path for firmwares with no HTTP surface (zigbee).
 */
void event_log_dump_all_to_serial(void);

/**
 * Serial console commands understood by the event-log listener task.
 *
 * TEST_* commands are recognised by the parser unconditionally but executed
 * only in builds with CONFIG_SMARTLAMP_TEST_API=y (BUG-137) — production
 * builds ignore them silently.
 */
typedef enum {
    EVENT_LOG_CMD_NONE = 0,
    EVENT_LOG_CMD_DUMP_LOG,
    /* BUG-193: the persisted cross-boot history, for firmwares whose only
     * extraction surface is serial. */
    EVENT_LOG_CMD_DUMP_LOG_ALL,
    EVENT_LOG_CMD_TEST_GET_THERMAL,
    EVENT_LOG_CMD_TEST_SET_TEMP,
    EVENT_LOG_CMD_TEST_CLEAR_TEMP,
    EVENT_LOG_CMD_TEST_GET_HEAP,
    EVENT_LOG_CMD_TEST_SET_ADC_MV,
    EVENT_LOG_CMD_TEST_CLEAR_ADC,
    /* BUG-18 (v0.5.0 M3): report the effects engine's OTA transfer cap so
     * the zigbee/custom-wifi benches can assert dim-during-transfer over
     * serial (ESPHome exposes the same via its test-overlay sensor). */
    EVENT_LOG_CMD_TEST_GET_XFER_CAP,
    /* BUG-28: heap-pressure injection for the low-heap warning test
     * (GAP-39). ALLOC_HEAP <bytes> pins that many bytes; FREE_HEAP releases
     * every pinned block. Both sample the monitor immediately. */
    EVENT_LOG_CMD_TEST_ALLOC_HEAP,
    EVENT_LOG_CMD_TEST_FREE_HEAP,
    /* BUG-294: write a RAW byte under the power-on key so the custom-wifi
     * suite can prove /api/config reports its own contract (0/1/2) whatever
     * the key holds. Since BUG-246 (NVS schema v3) that key is
     * NVS_KEY_BOOT_POWER, the canonical lamp_boot_power_t value; the verb
     * name is kept so CW-13i and older benches stay in step. */
    EVENT_LOG_CMD_TEST_SET_PWR_ON_RAW,
    /* BUG-166: inject a synthetic button press of N ms so the Zigbee button
     * (and its ZCL report) can be exercised on the bench. Injected at the
     * gesture-state-machine boundary, NOT at the pin — the electrical path
     * stays a manual test. The executor clamps the hold below the 10 s
     * factory-reset threshold, so this command can never unpair a board. */
    EVENT_LOG_CMD_TEST_BUTTON,
    /* BUG-236: truncate one preset slot to zero bytes — reproducing the torn
     * write that silently dropped every Scene recall for that slot. Turns a
     * ~4%-per-run flake into a test that fails 100% of the time before the
     * fix (ZB-62). */
    EVENT_LOG_CMD_TEST_TRUNCATE_PRESET,
    /* BUG-26: abort() from a short-lived task so the core-dump round trip
     * (panic → image in the coredump partition → GET /api/coredump) can be
     * driven on the bench (CW-93). The reply is written and flushed before
     * the task is created, so the host sees TEST_OK and then the panic. */
    EVENT_LOG_CMD_TEST_CRASH,
} event_log_cmd_t;

/**
 * @brief Classify one line received on the serial console.
 *
 * Pure function (host-testable, see test_event_log_cmds.c). For
 * EVENT_LOG_CMD_TEST_SET_TEMP, *arg receives the parsed temperature; a
 * malformed number yields EVENT_LOG_CMD_NONE rather than a half-parsed value.
 */
event_log_cmd_t event_log_parse_command(const char *line, float *arg);

#ifdef __cplusplus
}
#endif
