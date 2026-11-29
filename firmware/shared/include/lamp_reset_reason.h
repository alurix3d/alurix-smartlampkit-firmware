// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Reset reason reporting (BUG-248)
 *
 * BUG-248 reported the board vanishing from USB mid-suite and asked for "a
 * panic/rst: line" to explain it. Nobody ever got one, because of two gaps
 * this module closes:
 *
 *   1. **No firmware logged why it reset.** `esp_reset_reason()` appears
 *      nowhere in this repo, so a spontaneous reboot left no trace at all.
 *   2. **The ROM's own banner is unreachable.** On the ESP32-C6 the boot
 *      ROM prints `rst:0x.. (REASON)` while the USB-JTAG CDC device is still
 *      re-enumerating, so the host reliably misses it — every HIL log in the
 *      archive captures `mode:DIO, clock div:2` (a few lines later) but not
 *      one `rst:` line.
 *
 * So the app reports it instead, once, as early as it can: to serial for a
 * live monitor AND to the event log, which can be read back with DUMP_LOG
 * after the port returns. Note the log is a RAM ring (event_log_lite.c) and
 * does NOT survive the next reboot — it recovers a reason whose serial output
 * was lost to re-enumeration, not one from two resets ago.
 *
 * The name strings are a contract with the on-device suite
 * (helpers/reset_watch.py greps for them); the classification is host-tested
 * in firmware/tests/host/test_reset_reason.c.
 */

#pragma once

#include <stdbool.h>

#include "esp_system.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Short, stable name for a reset reason ("POWERON", "PANIC", "TASK_WDT", …).
 *
 * Never returns NULL: an enumerator this build does not know — a newer
 * ESP-IDF, or a garbage value — reports as "UNKNOWN" rather than indexing
 * off the end of the table.
 */
const char *lamp_reset_reason_name(esp_reset_reason_t reason);

/**
 * True if this reset can never be a deliberate act.
 *
 * The bench resets boards constantly and on purpose — PPPS power cycles
 * (POWERON), reboot endpoints and OTA installs (SW), esptool (USB/JTAG) — so
 * only a positively-identified fault (panic, watchdog, brownout, lockup)
 * counts. UNKNOWN is deliberately NOT a fault: it is suspicious, not proof,
 * and treating it as one would turn any ESP-IDF gap into a spurious red.
 */
bool lamp_reset_is_fault(esp_reset_reason_t reason);

/**
 * Read this boot's reset reason and record it to serial + the event log.
 *
 * Call once, early in app_main — after event_log_init() so the record is
 * persisted, and before anything that might itself reset. A fault-class
 * reason is logged at ERROR level so it stands out in a 200-line boot dump.
 */
void lamp_reset_reason_report(void);

#ifdef __cplusplus
}
#endif
