// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Custom Wi-Fi OTA Update Client
 * (BUG-11 check/install, BUG-142 SHA-256, BUG-143 HTTPS, BUG-31 UI backend)
 *
 * Implements the runtime update channel of docs/ota-architecture.md §3.2:
 * user-initiated checks against the static runtime manifest
 * (https://ota.alurix.io/custom-wifi/manifest.json, schema D2.3), the
 * dismissable banner state (D6.2), and installs through the shared OTA
 * download engine (lamp_ota_download) into the inactive slot with the
 * BUG-18 thermal-dim hooks wired.
 *
 * No background pings, no auto-update, no telemetry: a check runs only
 * when the web UI opens (capped at once per day, persisted across
 * reboots) or the user presses "Check for updates" (bypasses the cap).
 *
 * Clock note: custom-wifi deliberately runs no NTP (§6: local-network-only
 * by default). The once-per-day cap is anchored instead to the HTTP Date
 * header of the manifest response — the one connection this feature
 * already makes: each successful check advances the system clock to CDN
 * time, and on boot the clock is restored to at least the persisted
 * last-check stamp, so "one day" is measured against real time whenever a
 * check has ever succeeded and degrades to cumulative uptime otherwise.
 *
 * Decision logic (cap + banner visibility) is pure and lives in
 * fw_update_policy.c; this module supplies the I/O around it.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"
#include "lamp_fw_manifest.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Update-check state machine (independent of the download engine's). */
typedef enum {
    FW_UPD_CHECK_IDLE = 0,      /**< No check has run since boot */
    FW_UPD_CHECK_CHECKING,      /**< Manifest fetch in flight */
    FW_UPD_CHECK_OK,            /**< Last check completed (result cached) */
    FW_UPD_CHECK_FAILED,        /**< Last check failed (see last_error) */
} fw_upd_check_state_t;

/** Snapshot of the update client's state (thread-safe copy). */
typedef struct {
    fw_upd_check_state_t check_state;
    bool update_available;       /**< Manifest strictly newer than running (D1.2) */
    bool banner;                 /**< update_available AND not dismissed (D6.2) */
    lamp_fw_runtime_manifest_t manifest;  /**< Valid when check_state == OK */
    int64_t last_check;          /**< Epoch secs of last successful check, 0 never */
    char dismissed[16];          /**< Persistently dismissed version, "" if none */
    char last_error[96];         /**< Human-readable error when FAILED */
    bool reboot_pending;         /**< Install verified; reboot imminent */
} fw_update_status_t;

/**
 * Load persisted state (last check stamp, dismissed version) and restore
 * the clock lower-bound. Call once at boot, after lamp_nvs_migrate().
 */
esp_err_t fw_update_init(void);

/**
 * Request an update check.
 *
 * The fetch runs in its own background task (TLS needs more stack than an
 * httpd handler owns); poll fw_update_get_status() for the outcome.
 *
 * @param force     true for a manual "Check for updates" (bypasses the
 *                  daily cap and the failure backoff)
 * @param[out] started  true if a check task was actually started; false
 *                  when the cap/backoff suppressed it or one is running
 * @return ESP_OK (including suppressed checks), or a real error when the
 *         task could not be created
 */
esp_err_t fw_update_request_check(bool force, bool *started);

/**
 * BUG-355: call when the STA has an IP. If this boot restored a persisted
 * offer, one automatic check runs now — exempt from the daily cap, once —
 * so the offer is installable before the user opens the page instead of
 * depending on a single forced request at click time. Any other boot: no-op
 * (no background checks otherwise — §3.2 privacy stance is unchanged: this
 * is the same check the page would run, done earlier, only while an
 * undismissed offer the user has already seen is pending).
 */
void fw_update_on_network_ready(void);

/** Thread-safe snapshot of the client state. */
void fw_update_get_status(fw_update_status_t *out);

/**
 * Persistently dismiss an update version (D6.2). The banner stays hidden
 * for this and any older version; a strictly newer manifest version or a
 * manual check brings it back.
 *
 * @param version  bare "X.Y.Z" (must parse; ≤15 chars)
 */
esp_err_t fw_update_dismiss(const char *version);

/**
 * Start installing the update found by the last successful check.
 *
 * Downloads to the inactive OTA slot via the shared engine (streaming
 * SHA-256 + size verification, BUG-142; HTTPS via the certificate bundle,
 * BUG-143), dims the LEDs to ≤20% for the duration of the transfer
 * (BUG-18 hooks, REQ §10.4 — restored on every outcome), and on a
 * verified image sets the boot partition and reboots. Boot validation +
 * rollback (lamp_boot_validate, BUG-140) covers the new image.
 *
 * Strictly-newer only (D1.2): refuses when no update is available. A
 * download failure leaves the running firmware untouched.
 *
 * @return ESP_OK download started;
 *         ESP_ERR_INVALID_STATE no update available / already installing;
 *         ESP_ERR_NOT_FOUND no inactive OTA slot;
 *         ESP_ERR_INVALID_ARG manifest URL is not HTTPS
 */
esp_err_t fw_update_start_install(void);

/**
 * The running firmware's version reduced to bare "X.Y.Z" for customer
 * surfaces (D1.2: no tag prefix, no dev suffix, never "dirty"). Falls
 * back to the raw compiled string when it does not parse.
 */
void fw_update_current_version(char *buf, size_t buf_size);

#ifdef __cplusplus
}
#endif
