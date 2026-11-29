// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared OTA Download Engine (BUG-250)
 *
 * Downloads a firmware binary over HTTPS and writes it to a target
 * OTA partition. Computes SHA-256 incrementally during download for
 * integrity verification.
 *
 * Extracted from the setup portal's fw_download.c (portal contract v1,
 * D5.1/D6.2 in docs/ota-architecture.md). The portal's REST-visible
 * semantics — states, progress, errors, retry/resume behavior, and
 * callback timing — are preserved exactly; this engine is what every
 * OTA-capable firmware links (portal today; custom-wifi in Phase 4,
 * zigbee in Phase 6).
 *
 * Resilient against transient network failures:
 * - Automatic retry with exponential backoff. Attempts are not counted;
 *   the engine gives up only after LAMP_OTA_DL_GIVE_UP_MS with no forward
 *   progress (BUG-356) — a slow but moving transfer never trips it, a dead
 *   CDN or blocked host becomes a reported ERROR instead of a lamp dimmed
 *   forever.
 * - Every transient failure records its cause (BUG-344): the first three
 *   retries and every tenth after that reach the persistent event log with
 *   the byte offset, and the latest cause is in the status document.
 * - HTTP Range resume: on retry, resumes from the last successfully
 *   written byte offset, keeping the OTA handle and SHA-256 context
 *   alive across retries.
 * - Wi-Fi power save is disabled for the duration of the download
 *   task and restored on every exit path.
 *
 * The engine performs no NVS access: anything a firmware must persist
 * on completion (e.g. the portal's provisioned flag) happens in the
 * caller's on_verified_cb.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "esp_partition.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Download state machine states. */
typedef enum {
    LAMP_OTA_DL_IDLE,
    LAMP_OTA_DL_CONNECTING,
    LAMP_OTA_DL_DOWNLOADING,
    LAMP_OTA_DL_VERIFYING,
    LAMP_OTA_DL_COMPLETE,
    LAMP_OTA_DL_ERROR,
} lamp_ota_dl_state_t;

/** Give up after this long without a single new byte (BUG-356). Three
 *  minutes, not two: HTTP_TIMEOUT_MS is 120 s, so one hung socket read
 *  alone consumes two of them, and a shorter window would fire on a single
 *  hung attempt. Measured on the monotonic timer, reset whenever the byte
 *  count advances; attempts are never counted. */
#define LAMP_OTA_DL_GIVE_UP_MS 180000

/** Download status (read by the HTTP API for progress reporting). */
typedef struct {
    lamp_ota_dl_state_t state;
    size_t bytes_downloaded;
    size_t bytes_total;         /**< From Content-Length, 0 if unknown */
    int progress_pct;           /**< 0–100, -1 if total unknown */
    int retry_count;            /**< Number of retries so far */
    int elapsed_sec;            /**< Seconds since download started */
    char error_msg[128];        /**< Human-readable error on failure */
    char firmware_name[32];     /**< What's being downloaded */
    char retry_cause[48];       /**< Why the latest retry happened (BUG-344):
                                 *   "HTTP 503", "connect failed: …",
                                 *   "read error at N". "" before any retry. */
} lamp_ota_dl_status_t;

/** Download request configuration. */
typedef struct {
    const char *url;                    /**< HTTPS URL to firmware binary */
    const char *expected_sha256;        /**< Hex string, NULL to skip */
    size_t expected_size;               /**< Expected size, 0 to skip check */
    esp_partition_subtype_t target_slot;/**< OTA_0 or OTA_1 */
    const char *firmware_name;          /**< For status reporting */

    void (*pre_download_cb)(void);      /**< Called before the first HTTP attempt
                                         *   (e.g. tear down AP) */
    void (*post_any_cb)(void);          /**< Called in cleanup whenever pre_download_cb fired
                                         *   (success, error, or cancel) — use to restore AP */

    /* --- BUG-18 / D6.2: thermal-dim hook ---------------------------------
     * A firmware with lit LEDs must reduce heat while flash writes stall
     * the CPU (REQ §10.4: dim to ≤20%, ideally off with a subtle status
     * indication). The engine itself never touches LEDs; it only calls
     * these hooks at the right moments:
     *
     *   transfer_start_cb — invoked once, immediately before the first
     *       connection attempt (after pre_download_cb). Caller dims.
     *   transfer_end_cb   — invoked once from the task's cleanup path.
     *       GUARANTEED to fire on EVERY terminal outcome — success,
     *       error, or cancel — provided transfer_start_cb fired. A
     *       failed or cancelled download therefore always restores the
     *       caller's LED state; the caller never needs its own failure
     *       handling for the restore. Fired before post_any_cb (hooks
     *       unwind in reverse order of setup).
     *
     * Both may be NULL (the setup portal passes NULL: no lit LEDs during
     * setup). Custom-wifi (Phase 4) and zigbee (Phase 6) pass real
     * dim/restore callbacks. */
    void (*transfer_start_cb)(void);
    void (*transfer_end_cb)(void);

    void (*on_verified_cb)(void);       /**< Called once after the image is fully
                                         *   downloaded AND SHA-256/size verified,
                                         *   immediately after the state becomes
                                         *   LAMP_OTA_DL_COMPLETE. Never called on
                                         *   failure.
                                         *
                                         *   The engine itself records NOTHING
                                         *   persistent about a completed download.
                                         *   Any flow that must remember success —
                                         *   like the portal, which sets
                                         *   provisioned=1 and clears its dl_pend
                                         *   resume flag here — MUST wire this
                                         *   callback; with it NULL, nothing marks
                                         *   the download done, and a re-download
                                         *   loop on the next boot is the classic
                                         *   symptom. May be NULL only for flows
                                         *   with no post-verify persistence. */

    bool honor_prior_cancel;            /**< BUG-436: for a caller with a setup
                                         *   phase before start() (the portal's
                                         *   manifest fetch). true: a cancel since
                                         *   lamp_ota_download_reset_status() ends
                                         *   this download before it does anything
                                         *   ("Download canceled by user", no
                                         *   hooks, no flash write), and start()
                                         *   leaves the flag alone, so no cancel can
                                         *   land unseen. false: start() clears any
                                         *   earlier cancel, for a caller that only
                                         *   cancels a running download. */
} lamp_ota_download_request_t;

/**
 * Start a firmware download in a background FreeRTOS task.
 *
 * Only one download can be active at a time. Returns ESP_ERR_INVALID_STATE
 * if a download is already in progress — including the short window after
 * the previous download has published its terminal state (COMPLETE/ERROR)
 * but its task is still running the cleanup callbacks. A caller that polls
 * status and immediately restarts should treat ESP_ERR_INVALID_STATE as
 * "retry shortly", not as a hard failure.
 *
 * @param request  Download configuration (copied internally)
 * @return ESP_OK if background task started successfully
 */
esp_err_t lamp_ota_download_start(const lamp_ota_download_request_t *request);

/**
 * Get the current download status (thread-safe).
 *
 * @param[out] status  Populated with current state
 */
void lamp_ota_download_get_status(lamp_ota_dl_status_t *status);

/**
 * Check if a download is currently in progress.
 *
 * Intended as the UI busy-probe for runtime firmwares (Phase 4:
 * custom-wifi's Settings page disables "Update" while this is true).
 */
bool lamp_ota_download_in_progress(void);

/**
 * Request cancellation of the current download.
 * The download task will abort at its next safe point.
 *
 * ⚠️ The engine touches NO persistence: it only sets the cancel flag.
 * A caller that owns a persisted resume/intent flag — like the portal's
 * dl_pend/dl_fw NVS keys, which would otherwise auto-resume the download
 * on the next boot — MUST clear it at the call site, exactly as the
 * portal's download_cancel_handler does (lamp_ota_download_cancel()
 * followed by clear_dl_pending()).
 */
void lamp_ota_download_cancel(void);

/**
 * True when a cancel is waiting to be acted on (BUG-436), so a caller's setup
 * phase can stop early instead of finishing work the user has abandoned.
 * Cleared by lamp_ota_download_reset_status().
 */
bool lamp_ota_download_cancel_pending(void);

/**
 * Immediately reset the download status to IDLE with the given firmware name.
 *
 * Only call this when NO download is running (see
 * lamp_ota_download_in_progress()), before starting a new one — it lets
 * status pollers see a clean IDLE instead of the previous download's
 * stale terminal state (COMPLETE/ERROR) while the new download is still
 * setting up.
 *
 * ⚠️ NOT safe mid-download: it zeroes the running transfer's status back
 * to IDLE, falsifying progress/state reporting (and, before the engine
 * grew its internal task-active guard, it would have let a concurrent
 * lamp_ota_download_start() pass the busy check). Only the internal
 * guard — not this function's semantics — stands between that misuse
 * and a corrupted transfer; do not rely on it.
 *
 * It also clears the cancel flag (BUG-436): a new request starts here, so a
 * cancel from before it is stale and one from after it counts.
 */
void lamp_ota_download_reset_status(const char *firmware_name);

/**
 * Publish a failure that happened BEFORE a transfer could start (BUG-346).
 *
 * The engine's own error path is private to the download task, so a caller
 * that gives up before lamp_ota_download_start() — the portal's manifest
 * fetch failing, the firmware missing from the manifest, an origin-pin
 * reject, start() itself refusing — had no way to put "state: error +
 * reason" into the status document its UI already polls. The result was a
 * progress bar at 0 % forever with /api/download/status saying idle.
 *
 * Sets the state to LAMP_OTA_DL_ERROR with the formatted message and writes
 * the same "Download error: …" event-log line the task's own failures do.
 *
 * Refused with ESP_ERR_INVALID_STATE while a transfer owns the status —
 * from start() until the task's last act, including the cleanup window
 * after a terminal state — because a running transfer's outcome must never
 * be overwritten by a bystander. The message is truncated to
 * sizeof(error_msg).
 *
 * @return ESP_OK when published, ESP_ERR_INVALID_STATE when refused,
 *         ESP_ERR_INVALID_ARG on a NULL format.
 */
esp_err_t lamp_ota_download_report_failure(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif
