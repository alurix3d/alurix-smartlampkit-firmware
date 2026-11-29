// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot Validation & 3-Strike Factory Fallback (BUG-140)
 *
 * Spec: docs/ota-architecture.md §5 (D9.1–D9.4).
 *
 * Tier 1 (automatic rollback): an OTA-installed image boots in
 * ESP_OTA_IMG_PENDING_VERIFY and must call
 * esp_ota_mark_app_valid_cancel_rollback() after running crash-free for
 * 30 seconds — no functional checks, crash-free survival IS the criterion.
 * The rollback-enabled bootloader gives a pending image exactly ONE boot:
 * any reset before the mark lands makes the next boot ABORT the image and
 * revert to the previous slot. That single-boot revert is Tier 1 itself.
 *
 * 3-strike net (D9.2) — EPISODE semantics: because a pending image only
 * ever gets one boot, the shared NVS counter
 * (NVS_NS_DEVICE_CONFIG / NVS_KEY_BOOT_FAILS) counts *validation
 * episodes* — un-validated (PENDING_VERIFY) boots — accumulated across
 * separate install attempts, not repeated boots of one image. It is
 * incremented at the start of each pending boot and cleared when the 30 s
 * window completes, so an episode that ends in a crash/reset/power-cut
 * leaves its strike behind. The limit is checked BEFORE incrementing:
 * after LAMP_BOOT_FAIL_LIMIT consecutive failed episodes, the NEXT pending
 * boot erases the otadata partition — landing the device in the factory
 * partition (setup portal) — and restarts. Every boot below the limit,
 * including a healthy install arriving after failed episodes, gets its own
 * full validation chance. NVS is preserved: only the deliberate
 * 10-second-button factory reset wipes user data.
 *
 * A VALID or UNDEFINED (serially-flashed) image never counts: a user
 * power-cycling a healthy lamp three times fast is normal use and must
 * never land in the portal. The counter guards only the un-validated
 * window; chronic crashing of a validated image is Tier-2 / safe-mode
 * territory (D9.3).
 *
 * Usage (custom-wifi / zigbee app_main, and the ESPHome boot_validate
 * component):
 *
 *   nvs_flash_init();
 *   lamp_nvs_migrate();
 *   if (lamp_boot_validate_early()) { }   // no return on fallback
 *   lamp_boot_validate_start();           // arms the 30 s validation task
 */

#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** §5: crash-free window before an image is marked good. */
#define LAMP_BOOT_VALIDATE_WINDOW_MS   30000

/** D9.2: consecutive failed validation episodes before factory fallback. */
#define LAMP_BOOT_FAIL_LIMIT           3

/**
 * Early-boot 3-strike counter (D9.2). Call first thing in app_main —
 * right after lamp_nvs_migrate(), before Wi-Fi/Zigbee/effects.
 *
 * Only when the running image is ESP_OTA_IMG_PENDING_VERIFY (absent
 * counter key reads as 0):
 *  - counter already >= LAMP_BOOT_FAIL_LIMIT (three failed episodes — or a
 *    stale value left by a power cut mid-fallback): trigger the factory
 *    fallback — erase otadata (next boot → factory/portal, NVS preserved),
 *    clear the counter ONLY if the erase succeeded (so a failed erase
 *    retries on the next un-validated boot), log, esp_restart();
 *  - otherwise: increment the counter, commit, and proceed — the current
 *    boot gets its own 30 s validation chance.
 *
 * @return true if factory fallback was triggered (on target esp_restart()
 *         never returns — the value is observable in host tests); false
 *         when the image is VALID/UNDEFINED or the episode count is below
 *         the limit.
 */
bool lamp_boot_validate_early(void);

/**
 * Start the 30-second boot-validation task (D9.1). Call from app_main
 * after lamp_boot_validate_early().
 *
 * A small dedicated FreeRTOS task (4096-byte stack, low priority) sleeps
 * out the window, then:
 *  - running image PENDING_VERIFY → esp_ota_mark_app_valid_cancel_rollback()
 *    and one event_log_write("ota", ...) line;
 *  - running image VALID/UNDEFINED (serially flashed, or already marked —
 *    e.g. by ESPHome's safe_mode) → the mark call is skipped (debug log
 *    only);
 *  - in both cases NVS_KEY_BOOT_FAILS is reset to 0, ending the episode —
 *    then the task deletes itself.
 *
 * Crash-free is defined as simply reaching the end of the window (§5 — no
 * functional checks by design).
 *
 * @return ESP_OK if the task was created.
 */
esp_err_t lamp_boot_validate_start(void);

#ifdef __cplusplus
}
#endif
