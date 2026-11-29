// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared OTA Download Engine (BUG-250)
 *
 * Downloads a firmware binary over HTTPS and writes it to a target
 * OTA partition with streaming SHA-256 verification.
 *
 * Extracted verbatim from the setup portal's fw_download.c — the
 * portal's shipped semantics (contract v1) are frozen, so behavior
 * here must stay byte-identical for portal callers. See
 * lamp_ota_download.h for the caller-facing contract, including the
 * BUG-18 thermal-dim hook.
 *
 * Resilient download strategy:
 *   1. On transient HTTP/TLS errors, retry with backoff for as long as
 *      bytes keep arriving; give up after LAMP_OTA_DL_GIVE_UP_MS without
 *      a single new byte (BUG-356). Each retry's cause is recorded
 *      (BUG-344).
 *   2. On retry, use HTTP Range header to resume from the last byte
 *      written.  The OTA handle and SHA-256 context survive across
 *      retries so no data is re-downloaded or re-hashed.
 *   3. Wi-Fi power save is disabled for the duration of the download
 *      task to maximise throughput and minimise TLS read timeouts.
 */

#include "lamp_ota_download.h"
#include "lamp_err_str.h"
#include "event_log.h"

#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_crt_bundle.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "mbedtls/sha256.h"

static const char *TAG = "fw-download";

#define DL_CHUNK_SIZE   4096
#define DL_TASK_STACK   6144
#define DL_TASK_PRIO    3    /* Below httpd (5) so web UI gets CPU preference */

/** Retries are unlimited in COUNT — weak-signal environments legitimately
 *  need dozens — but not in TIME: LAMP_OTA_DL_GIVE_UP_MS (header) without
 *  a new byte ends the download with a reported error (BUG-356). Before
 *  that, a dead CDN kept the lamp dimmed to 20 % until a power cycle. */

/** HTTP timeout — generous to cope with weak Wi-Fi + flash erase jitter.
 *  If bench evidence shows hung reads dominate the give-up window, this is
 *  the tunable — not the window (BUG-356). */
#define HTTP_TIMEOUT_MS 120000

/** Initial backoff delay (ms).  Doubled on each retry (capped at 30 s). */
#define BACKOFF_INIT_MS 3000
#define BACKOFF_MAX_MS  30000

/** Retry causes reach the persistent log for the first N retries and every
 *  Mth after that (BUG-344): enough to diagnose a stall without a 400-retry
 *  transfer filling the 16 KB log. */
#define RETRY_LOG_FIRST 3
#define RETRY_LOG_EVERY 10

/* --- Shared state (protected by mutex) --- */
static SemaphoreHandle_t s_mutex = NULL;
static lamp_ota_dl_status_t s_status = { .state = LAMP_OTA_DL_IDLE };
static lamp_ota_download_request_t s_request;
static volatile bool s_cancel_requested = false;
static volatile bool s_pre_cb_called = false;      /* true when pre_download_cb has fired */
static volatile bool s_transfer_cb_called = false; /* true when transfer_start_cb has fired (BUG-18) */
/* True from lamp_ota_download_start() until the download task's very last
 * act, AFTER every cleanup callback has run.  The terminal status
 * (COMPLETE/ERROR) is set BEFORE cleanup, so a status-based busy check
 * alone leaves a window where a poller could restart the engine while the
 * old task is still unwinding — overwriting s_request and the callback
 * flags, and breaking the transfer_end_cb/post_any_cb guarantees.  This
 * flag closes that window: start() refuses while it is set. */
static volatile bool s_task_active = false;
static struct timeval s_dl_start_time;

/* BUG-263 (1, 2): the last progress quarter (1..3 for 25/50/75 %) written
 * to the event log for THIS download. File-static (not function-static) so
 * start() can reset it — the old function-static never reset, and a second
 * download that ended on the same pct silently skipped its lines. */
static int s_last_logged_quarter = 0;

/* BUG-263 (4): the ETag of the body being downloaded. Captured from the
 * first 200 response's headers (a strong validator only — RFC 7233 §3.2
 * forbids a weak one in If-Range) and sent as If-Range on every Range
 * resume, so a server whose binary changed under a retry answers 200 with
 * the new body — which the engine already restarts on — instead of 206
 * with bytes of a different file that only the final SHA-256 would catch.
 * s_etag_pending is what the header callback saw during THIS response;
 * it is adopted only once the status is known to be 200. */
#define ETAG_MAX 80
static char s_etag[ETAG_MAX];
static char s_etag_pending[ETAG_MAX];

/* Buffers for copying strings from the request */
static char s_url_buf[256];
static char s_sha_buf[65];
static char s_name_buf[32];

/* --- Pure helpers ---------------------------------------------------
 * File-static engine internals.  Host tests compile this module via
 * #include (firmware/tests/host/test_ota_download.c) and exercise them
 * directly — they are deliberately NOT part of the public header. --- */

/** Verdict of the pre-write size validation. */
typedef enum {
    LAMP_OTA_SIZE_OK,        /**< Acceptable (or checks not applicable) */
    LAMP_OTA_SIZE_MISMATCH,  /**< Content-Length differs from expected_size */
    LAMP_OTA_SIZE_TOO_LARGE, /**< Image does not fit the target partition */
} lamp_ota_size_verdict_t;

/** Format a 32-byte SHA-256 digest as a 64-char lowercase hex string. */
static void lamp_ota_digest_to_hex(const uint8_t digest[32], char out_hex[65])
{
    for (int i = 0; i < 32; i++) {
        sprintf(out_hex + i * 2, "%02x", digest[i]);
    }
    out_hex[64] = '\0';
}

/** Compare a digest against an expected hex string (case-insensitive);
 *  false if expected_hex is NULL. */
static bool lamp_ota_digest_matches(const uint8_t digest[32], const char *expected_hex)
{
    if (expected_hex == NULL) {
        return false;
    }
    char hex[65];
    lamp_ota_digest_to_hex(digest, hex);
    return strcasecmp(hex, expected_hex) == 0;
}

/** Validate the announced download size before any flash write.
 *  total_size 0 = unknown, expected_size 0 = skip the mismatch check. */
static lamp_ota_size_verdict_t lamp_ota_check_size(size_t total_size,
                                                   size_t expected_size,
                                                   size_t partition_size)
{
    if (expected_size > 0 && total_size > 0 && total_size != expected_size) {
        return LAMP_OTA_SIZE_MISMATCH;
    }
    if (total_size > 0 && total_size > partition_size) {
        return LAMP_OTA_SIZE_TOO_LARGE;
    }
    return LAMP_OTA_SIZE_OK;
}

/** Record a response header if it is a usable ETag (BUG-263).
 *  Case-insensitive key; a weak validator ("W/...") or an over-long value is
 *  ignored — sending either as If-Range would be wrong, not merely useless. */
static void lamp_ota_note_header(const char *key, const char *value)
{
    if (key == NULL || value == NULL) return;
    if (strcasecmp(key, "ETag") != 0) return;
    if (value[0] == 'W' && value[1] == '/') return;
    if (strlen(value) >= sizeof(s_etag_pending)) return;
    strcpy(s_etag_pending, value);
}

static esp_err_t dl_http_event(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_HEADER) {
        lamp_ota_note_header(evt->header_key, evt->header_value);
    }
    return ESP_OK;
}

static void set_state(lamp_ota_dl_state_t state)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.state = state;
    xSemaphoreGive(s_mutex);
}

static void set_error(const char *fmt, ...)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.state = LAMP_OTA_DL_ERROR;
    va_list args;
    va_start(args, fmt);
    vsnprintf(s_status.error_msg, sizeof(s_status.error_msg), fmt, args);
    va_end(args);
    xSemaphoreGive(s_mutex);
    ESP_LOGE(TAG, "Download error: %s", s_status.error_msg);
    event_log_write("ota", "Download error: %s", s_status.error_msg);
}

/** Record why the current attempt is about to return "transient" (BUG-344):
 *  kept for the retry-loop's log line and published in the status document
 *  so /api/update/status can say more than retry_count. */
static void note_transient(const char *fmt, ...)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    va_list args;
    va_start(args, fmt);
    vsnprintf(s_status.retry_cause, sizeof(s_status.retry_cause), fmt, args);
    va_end(args);
    xSemaphoreGive(s_mutex);
}

static void update_progress(size_t downloaded, size_t total, int retries)
{
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    s_status.bytes_downloaded = downloaded;
    s_status.bytes_total = total;
    s_status.progress_pct = (total > 0) ? (int)(downloaded * 100 / total) : -1;
    s_status.retry_count = retries;
    int current_pct = s_status.progress_pct;
    xSemaphoreGive(s_mutex);

    /* BUG-263 (2): log on CROSSING a quarter, not on landing exactly on
     * one — a 4 KB chunk against a 1.2 MB image steps ~0.3 % at a time, but
     * a Range resume or a small image can jump 24 → 26 % and the old
     * `pct % 25 == 0` test never fired. 100 % is the completion line's. */
    int quarter = (current_pct > 0) ? current_pct / 25 : 0;
    if (quarter > s_last_logged_quarter && quarter < 4) {
        s_last_logged_quarter = quarter;
        event_log_write("ota", "Download progress: %d%%", quarter * 25);
    }
}

/* ------------------------------------------------------------------ */
/*  Attempt a single HTTP(S) download session (full or Range-resume)  */
/* ------------------------------------------------------------------ */

/**
 * Return codes from attempt_download():
 *   0   = success (all bytes received)
 *   1   = transient error (should retry)
 *  -1   = permanent error (abort)
 */
static int attempt_download(
    const esp_partition_t *target,
    esp_ota_handle_t *ota_handle,
    bool *ota_begun,
    uint8_t *chunk_buf,
    mbedtls_sha256_context *sha_ctx,
    size_t *downloaded,
    size_t *total_size,
    int retry_num)
{
    esp_err_t err;
    esp_http_client_handle_t http_client = NULL;

    set_state(LAMP_OTA_DL_CONNECTING);

    esp_http_client_config_t http_config = {
        .url = s_request.url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .buffer_size = DL_CHUNK_SIZE,
        .buffer_size_tx = 512,
        .keep_alive_enable = true,
        .keep_alive_idle = 10,
        .keep_alive_interval = 10,
        .keep_alive_count = 5,
        .event_handler = dl_http_event,   /* BUG-263: ETag capture */
    };
    s_etag_pending[0] = '\0';
    http_client = esp_http_client_init(&http_config);
    if (http_client == NULL) {
        set_error("HTTP client init failed.");
        return -1; /* permanent */
    }

    /* ---- Resume support: set Range header if we have partial data ---- */
    char range_header[48] = {0};
    if (*downloaded > 0) {
        snprintf(range_header, sizeof(range_header),
                 "bytes=%u-", (unsigned int)*downloaded);
        esp_http_client_set_header(http_client, "Range", range_header);
        if (s_etag[0] != '\0') {
            /* BUG-263 (4): bind the resume to the body we started on. A
             * server that no longer has that exact body must answer 200
             * (full, new body) — handled below as a restart — rather than
             * 206 with a slice of something else. */
            esp_http_client_set_header(http_client, "If-Range", s_etag);
        }
        ESP_LOGI(TAG, "Resuming download from byte %u (retry %d)",
                 (unsigned int)*downloaded, retry_num);
    }

    /* Open connection */
    err = esp_http_client_open(http_client, 0);
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGW(TAG, "HTTP connect failed: %s (retry %d)",
                 lamp_err_str(err, eb, sizeof(eb)), retry_num);
        note_transient("connect failed: %s", lamp_err_str(err, eb, sizeof(eb)));
        esp_http_client_cleanup(http_client);
        return 1; /* transient */
    }

    int content_length = esp_http_client_fetch_headers(http_client);
    int status_code = esp_http_client_get_status_code(http_client);

    /* Accept 200 (full body) or 206 (partial/range response) */
    if (status_code == 200) {
        /* Server ignored Range or we didn't send one — full body */
        if (*downloaded > 0) {
            /* We asked for a Range but got 200 — server doesn't support it.
             * We must restart from scratch. */
            ESP_LOGW(TAG, "Server returned 200 instead of 206 — "
                     "restarting from beginning");

            /* Abort and re-begin OTA to erase */
            if (*ota_begun) {
                esp_ota_abort(*ota_handle);
                *ota_begun = false;
            }
            mbedtls_sha256_free(sha_ctx);
            mbedtls_sha256_init(sha_ctx);
            if (mbedtls_sha256_starts(sha_ctx, 0) != 0) {
                esp_http_client_close(http_client);
                esp_http_client_cleanup(http_client);
                set_error("SHA-256 re-init failed.");
                return -1;
            }
            *downloaded = 0;
        }

        /* SH-10: fetch_headers() reports 0 for a chunked or close-delimited
         * body. Fall back to the manifest's size, so an early EOF on such a
         * body is a Range resume rather than "complete". */
        *total_size = (content_length > 0) ? (size_t)content_length
                                           : s_request.expected_size;

        /* A 200 is the body we will be verifying; its ETag (if any) is the
         * validator for every later Range resume. Adopted here and not in
         * the header callback so a 5xx error page's ETag never binds a
         * retry to the wrong resource. */
        strcpy(s_etag, s_etag_pending);

    } else if (status_code == 206) {
        /* Partial content — range resume accepted */
        ESP_LOGI(TAG, "206 Partial Content — resuming from %u", (unsigned int)*downloaded);

        /* total_size was set on the original 200 response; keep it.
         * content_length here is the remaining bytes. */

    } else {
        ESP_LOGW(TAG, "HTTP %d (expected 200/206), retry %d",
                 status_code, retry_num);
        esp_http_client_close(http_client);
        esp_http_client_cleanup(http_client);
        if (status_code >= 500) {
            note_transient("HTTP %d", status_code);
            return 1;   /* 5xx = transient — retry with backoff/resume */
        }
        /* 4xx (binary gone, access revoked, …) is permanent. BUG-254's
         * UPD-52 fault case found this path returned -1 WITHOUT set_error:
         * the status stayed CONNECTING forever — a wedged engine (busy
         * refuses any new install) with no surfaced cause. Report it. */
        set_error("HTTP %d fetching firmware.", status_code);
        return -1;
    }

    /* ---- Verify sizes (only on first connection) ---- */
    if (*downloaded == 0) {
        switch (lamp_ota_check_size(*total_size, s_request.expected_size,
                                    target->size)) {
        case LAMP_OTA_SIZE_MISMATCH:
            set_error("Size mismatch: expected %u, got %u.",
                      (unsigned int)s_request.expected_size, (unsigned int)*total_size);
            esp_http_client_close(http_client);
            esp_http_client_cleanup(http_client);
            return -1;
        case LAMP_OTA_SIZE_TOO_LARGE:
            set_error("Firmware too large: %u > partition %lu.",
                      (unsigned int)*total_size, target->size);
            esp_http_client_close(http_client);
            esp_http_client_cleanup(http_client);
            return -1;
        case LAMP_OTA_SIZE_OK:
            break;
        }

        ESP_LOGI(TAG, "Starting download: %u bytes from %s",
                 (unsigned int)*total_size, s_request.url);
        event_log_write("ota", "Starting download: %u bytes to %s", (unsigned int)*total_size, target->label);
    }

    /* ---- Begin OTA (only on first successful connection) ---- */
    if (!*ota_begun) {
        /* Use OTA_SIZE_UNKNOWN so sectors are erased on-demand rather
         * than pre-erasing the entire partition (which blocks flash/WiFi). */
        err = esp_ota_begin(target, OTA_SIZE_UNKNOWN, ota_handle);
        if (err != ESP_OK) {
            char eb[LAMP_ERR_STR_LEN];
            set_error("OTA begin failed: %s.", lamp_err_str(err, eb, sizeof(eb)));
            esp_http_client_close(http_client);
            esp_http_client_cleanup(http_client);
            return -1;
        }
        *ota_begun = true;
    }

    /* ---- Stream download → SHA-256 → OTA write ---- */
    set_state(LAMP_OTA_DL_DOWNLOADING);

    while (1) {
        /* BUG-347: a user cancel must land within one chunk, not after the
         * current attempt has streamed the whole image (UPD-62 caught the
         * engine finishing a healthy transfer that had been cancelled at
         * 20 %). Return "transient" and let the loop's cancel check, which
         * runs first, report it. */
        if (s_cancel_requested) {
            note_transient("canceled at %u", (unsigned int)*downloaded);
            esp_http_client_close(http_client);
            esp_http_client_cleanup(http_client);
            return 1;
        }
        int read_len = esp_http_client_read(http_client, (char *)chunk_buf,
                                            DL_CHUNK_SIZE);
        if (read_len < 0) {
            ESP_LOGW(TAG, "Read error at %u bytes (retry %d)",
                     (unsigned int)*downloaded, retry_num);
            note_transient("read error at %u", (unsigned int)*downloaded);
            esp_http_client_close(http_client);
            esp_http_client_cleanup(http_client);
            return 1; /* transient — will retry with Range resume */
        }
        if (read_len == 0) {
            /* Stream ended — check if we have all data. An empty body is
             * never firmware (SH-10). */
            if (*downloaded == 0 ||
                (*total_size > 0 && *downloaded < *total_size)) {
                ESP_LOGW(TAG, "Connection closed early: %u of %u bytes",
                         (unsigned int)*downloaded, (unsigned int)*total_size);
                note_transient("closed early at %u/%u",
                               (unsigned int)*downloaded, (unsigned int)*total_size);
                esp_http_client_close(http_client);
                esp_http_client_cleanup(http_client);
                return 1; /* transient — will retry with Range resume */
            }
            break; /* success */
        }

        /* Update SHA-256 */
        if (mbedtls_sha256_update(sha_ctx, chunk_buf, read_len) != 0) {
            set_error("SHA-256 update failed.");
            esp_http_client_close(http_client);
            esp_http_client_cleanup(http_client);
            return -1;
        }

        /* Write to partition */
        err = esp_ota_write(*ota_handle, chunk_buf, read_len);
        if (err != ESP_OK) {
            char eb[LAMP_ERR_STR_LEN];
            set_error("OTA write failed at %u: %s.",
                      (unsigned int)*downloaded, lamp_err_str(err, eb, sizeof(eb)));
            esp_http_client_close(http_client);
            esp_http_client_cleanup(http_client);
            return -1;
        }

        *downloaded += read_len;
        update_progress(*downloaded, *total_size, retry_num);

        /* Yield to web server — a real delay (not just taskYIELD) is
         * required on single-core ESP32-C6 so the httpd task can
         * process browser sockets between flash-locking OTA writes. */
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    /* Clean exit from this HTTP session */
    esp_http_client_close(http_client);
    esp_http_client_cleanup(http_client);
    return 0; /* success */
}

/* ------------------------------------------------------------------ */
/*  Main download task — orchestrates retries                         */
/* ------------------------------------------------------------------ */

static void download_task(void *pvParameters)
{
    esp_ota_handle_t ota_handle = 0;
    uint8_t *chunk_buf = NULL;
    mbedtls_sha256_context sha_ctx;
    bool sha_ctx_init = false;
    bool ota_begun = false;
    size_t downloaded = 0;
    size_t total_size = 0;

    /* Disable Wi-Fi power save during download.  Modem sleep adds
     * latency to TCP/TLS reads, reducing throughput to ~4 KB/s when
     * the flash is also busy with sector erases.  The caller's
     * pre-download mode is saved and restored on every exit path
     * (the portal runs WIFI_PS_MIN_MODEM; other firmwares may not). */
    wifi_ps_type_t prev_ps = WIFI_PS_MIN_MODEM;
    esp_wifi_get_ps(&prev_ps);
    esp_wifi_set_ps(WIFI_PS_NONE);

    /* BUG-436: canceled before this task existed (honor_prior_cancel). Stop
     * before any hook runs: the portal's AP stays up and no flash is touched. */
    if (s_cancel_requested) {
        set_error("Download canceled by user.");
        goto cleanup;
    }

    /* Find the target partition */
    const esp_partition_t *target = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, s_request.target_slot, NULL);
    if (target == NULL) {
        set_error("Target partition not found (subtype 0x%x).",
                  s_request.target_slot);
        goto cleanup;
    }
    ESP_LOGI(TAG, "Target partition: %s (offset=0x%lx, size=%lu)",
             target->label, target->address, target->size);

    /* Allocate chunk buffer */
    chunk_buf = malloc(DL_CHUNK_SIZE);
    if (chunk_buf == NULL) {
        set_error("Failed to allocate %d byte buffer.", DL_CHUNK_SIZE);
        goto cleanup;
    }

    /* Initialize SHA-256 context */
    mbedtls_sha256_init(&sha_ctx);
    sha_ctx_init = true;
    if (mbedtls_sha256_starts(&sha_ctx, 0) != 0) {
        set_error("SHA-256 init failed.");
        goto cleanup;
    }

    /* ---- Invoke pre-download hook (e.g. tear down AP for STA-only mode) ---- */
    if (s_request.pre_download_cb) {
        ESP_LOGI(TAG, "Calling pre-download hook...");
        s_pre_cb_called = true;
        s_request.pre_download_cb();
    }

    /* ---- BUG-18: transfer-start hook (caller dims LEDs to ≤20%) ---- */
    if (s_request.transfer_start_cb) {
        ESP_LOGI(TAG, "Calling transfer-start hook (thermal dim)...");
        s_transfer_cb_called = true;
        s_request.transfer_start_cb();
    }

    /* ---- Retry loop ---- */
    int backoff_ms = BACKOFF_INIT_MS;

    /* BUG-356: the no-progress clock. Monotonic on purpose — the update
     * client's Date-header anchor can jump gettimeofday() mid-download.
     * Starts at install start, reset every time `downloaded` advances. */
    int64_t last_progress_us = esp_timer_get_time();

    for (int attempt = 0; /* unlimited in count; bounded in time below */; attempt++) {
        /* Check for cancel request */
        if (s_cancel_requested) {
            set_error("Download canceled by user.");
            goto cleanup;
        }
        if (attempt > 0) {
            int64_t stalled_ms = (esp_timer_get_time() - last_progress_us) / 1000;
            if (stalled_ms >= LAMP_OTA_DL_GIVE_UP_MS) {
                /* Transient never became success: report it. The status
                 * document keeps retry_cause; cleanup restores the LEDs. */
                char cause[sizeof(s_status.retry_cause)];
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                memcpy(cause, s_status.retry_cause, sizeof(cause));
                xSemaphoreGive(s_mutex);
                set_error("No progress for %d min after %d attempts: %s.",
                          (int)(LAMP_OTA_DL_GIVE_UP_MS / 60000), attempt,
                          cause[0] ? cause : "no response");
                goto cleanup;
            }

            ESP_LOGW(TAG, "Retry %d in %d ms (downloaded %u/%u so far)",
                     attempt, backoff_ms, (unsigned int)downloaded, (unsigned int)total_size);
            if (attempt <= RETRY_LOG_FIRST || attempt % RETRY_LOG_EVERY == 0) {
                /* BUG-344: the cause and the offset, persisted. */
                char cause[sizeof(s_status.retry_cause)];
                xSemaphoreTake(s_mutex, portMAX_DELAY);
                memcpy(cause, s_status.retry_cause, sizeof(cause));
                xSemaphoreGive(s_mutex);
                event_log_write("ota", "Retry %d: %s (%u/%u bytes)", attempt,
                                cause[0] ? cause : "no response",
                                (unsigned int)downloaded, (unsigned int)total_size);
            }
            update_progress(downloaded, total_size, attempt);
            /* Sliced so a cancel during a 30 s backoff lands in ≤250 ms. */
            for (int waited = 0; waited < backoff_ms && !s_cancel_requested;
                 waited += 250) {
                vTaskDelay(pdMS_TO_TICKS(250));
            }
            if (s_cancel_requested) {
                set_error("Download canceled by user.");
                goto cleanup;
            }

            /* Exponential backoff with cap */
            backoff_ms = (backoff_ms * 2 > BACKOFF_MAX_MS)
                         ? BACKOFF_MAX_MS : backoff_ms * 2;

            /* Wait for Wi-Fi STA to have an IP before retrying.
             * The link may have dropped during the previous attempt. */
            esp_netif_t *sta_nif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
            if (sta_nif) {
                esp_netif_ip_info_t ip_info;
                for (int w = 0; w < 20; w++) { /* up to 10 s */
                    if (esp_netif_get_ip_info(sta_nif, &ip_info) == ESP_OK &&
                        ip_info.ip.addr != 0) {
                        break;
                    }
                    ESP_LOGW(TAG, "Waiting for STA IP... (%d/20)", w + 1);
                    vTaskDelay(pdMS_TO_TICKS(500));
                }
            }
        }

        size_t downloaded_before = downloaded;

        int rc = attempt_download(
            target, &ota_handle, &ota_begun,
            chunk_buf, &sha_ctx,
            &downloaded, &total_size, attempt);

        if (rc == 0) {
            /* Success — exit retry loop */
            break;
        }
        if (rc < 0) {
            /* Permanent error — already set via set_error() */
            goto cleanup;
        }
        /* rc > 0 = transient error — loop will retry */

        /* If we made forward progress, reset backoff so we respond
         * quickly when conditions improve after a slow spell — and the
         * give-up clock, so a moving transfer never trips it. */
        if (downloaded > downloaded_before) {
            backoff_ms = BACKOFF_INIT_MS;
            last_progress_us = esp_timer_get_time();
        }
    }

    /* ---- Finalize OTA ---- */
    esp_err_t err = esp_ota_end(ota_handle);
    ota_begun = false;  /* esp_ota_end frees the handle */
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        set_error("OTA end failed: %s (image may be invalid).",
                  lamp_err_str(err, eb, sizeof(eb)));
        goto cleanup;
    }

    /* ---- Verify SHA-256 ---- */
    set_state(LAMP_OTA_DL_VERIFYING);
    bool sha_verified = false;
    if (s_request.expected_sha256 != NULL &&
        strlen(s_request.expected_sha256) == 64) {
        uint8_t sha_result[32];
        if (mbedtls_sha256_finish(&sha_ctx, sha_result) != 0) {
            set_error("SHA-256 finish failed.");
            goto cleanup;
        }

        char sha_hex[65];
        lamp_ota_digest_to_hex(sha_result, sha_hex);

        if (!lamp_ota_digest_matches(sha_result, s_request.expected_sha256)) {
            set_error("SHA-256 mismatch: expected %.16s..., got %.16s...",
                      s_request.expected_sha256, sha_hex);
            goto cleanup;
        }
        ESP_LOGI(TAG, "SHA-256 verified: %.16s...", sha_hex);
        sha_verified = true;
    } else {
        ESP_LOGW(TAG, "No SHA-256 expected — skipping verification");
    }

    /* ---- Success! ---- */
    ESP_LOGI(TAG, "Download complete: %u bytes written to %s",
             (unsigned int)downloaded, target->label);
    /* BUG-273: the persistent event log must be truthful — "verified"
     * only when a SHA-256 comparison actually happened. */
    if (sha_verified) {
        event_log_write("ota", "Download complete and verified (%u bytes)",
                        (unsigned int)downloaded);
    } else {
        event_log_write("ota", "Download complete (%u bytes). No SHA-256 provided. Hash NOT verified.",
                        (unsigned int)downloaded);
    }
    set_state(LAMP_OTA_DL_COMPLETE);

    /* Caller completion hook — runs only after full verification, at the
     * exact point the portal used to persist provisioned=1 (setting it any
     * earlier creates a power-cycle gap where the device appears
     * provisioned but has no valid firmware in the OTA slot). */
    if (s_request.on_verified_cb) {
        s_request.on_verified_cb();
    }

cleanup:
    if (ota_begun) {
        esp_ota_abort(ota_handle);
    }
    if (sha_ctx_init) {
        mbedtls_sha256_free(&sha_ctx);
    }
    free(chunk_buf);
    /* Restore the caller's pre-download power-save mode */
    esp_wifi_set_ps(prev_ps);
    /* BUG-18: transfer-end hook (caller restores LED state).  Runs on
     * EVERY terminal path — success, error, or cancel — whenever the
     * transfer-start hook fired.  Hooks unwind in reverse order of
     * setup, so this fires before the AP-restore hook below. */
    if (s_transfer_cb_called && s_request.transfer_end_cb) {
        ESP_LOGI(TAG, "Calling transfer-end hook (thermal restore)...");
        s_transfer_cb_called = false;
        s_request.transfer_end_cb();
    }
    /* Restore AP if the pre-download hook had torn it down.  This runs on
     * every terminal path (success, error, or cancel) so the portal is
     * reachable again after any download outcome. */
    if (s_pre_cb_called && s_request.post_any_cb) {
        ESP_LOGI(TAG, "Calling post-download hook (AP restore)...");
        s_pre_cb_called = false;
        s_request.post_any_cb();
    }
    /* Last act: allow a new download to start.  Must come after every
     * callback above, or a restart could overwrite s_request and the
     * callback flags while this task is still unwinding. */
    s_task_active = false;
    vTaskDelete(NULL);
}

/* --- Public API --- */

/* The engine is busy from start() until the task's last act — including the
 * pre-download hook and the post-terminal cleanup callbacks, when the state
 * alone reads IDLE or COMPLETE/ERROR (SH-09). Caller holds s_mutex. */
static bool busy_locked(void)
{
    return s_task_active ||
           s_status.state == LAMP_OTA_DL_CONNECTING ||
           s_status.state == LAMP_OTA_DL_DOWNLOADING ||
           s_status.state == LAMP_OTA_DL_VERIFYING;
}

esp_err_t lamp_ota_download_start(const lamp_ota_download_request_t *request)
{
    if (request == NULL || request->url == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Create mutex on first call */
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
        if (s_mutex == NULL) return ESP_ERR_NO_MEM;
    }

    /* Check if already downloading.  s_task_active covers the window
     * where the previous task has already published its terminal state
     * (COMPLETE/ERROR) but is still running its cleanup callbacks — a
     * restart there would corrupt s_request mid-unwind and break the
     * transfer_end_cb/post_any_cb guarantees.  The caller sees the same
     * ESP_ERR_INVALID_STATE either way; poll and retry shortly. */
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (busy_locked()) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }

    /* Copy request into static buffers (task outlives caller's stack) */
    strncpy(s_url_buf, request->url, sizeof(s_url_buf) - 1);
    s_url_buf[sizeof(s_url_buf) - 1] = '\0';
    s_request.url = s_url_buf;

    if (request->expected_sha256) {
        strncpy(s_sha_buf, request->expected_sha256, sizeof(s_sha_buf) - 1);
        s_sha_buf[sizeof(s_sha_buf) - 1] = '\0';
        s_request.expected_sha256 = s_sha_buf;
    } else {
        s_request.expected_sha256 = NULL;
    }

    if (request->firmware_name) {
        strncpy(s_name_buf, request->firmware_name, sizeof(s_name_buf) - 1);
        s_name_buf[sizeof(s_name_buf) - 1] = '\0';
        s_request.firmware_name = s_name_buf;
    } else {
        s_request.firmware_name = "unknown";
    }

    s_request.expected_size = request->expected_size;
    s_request.target_slot = request->target_slot;
    s_request.pre_download_cb   = request->pre_download_cb;   /* may be NULL */
    s_request.post_any_cb       = request->post_any_cb;       /* may be NULL */
    s_request.transfer_start_cb = request->transfer_start_cb; /* may be NULL */
    s_request.transfer_end_cb   = request->transfer_end_cb;   /* may be NULL */
    s_request.on_verified_cb    = request->on_verified_cb;    /* may be NULL */
    s_pre_cb_called = false;
    s_transfer_cb_called = false;

    /* Reset status */
    memset(&s_status, 0, sizeof(s_status));
    s_status.state = LAMP_OTA_DL_CONNECTING;
    strncpy(s_status.firmware_name, s_request.firmware_name,
            sizeof(s_status.firmware_name) - 1);
    if (!request->honor_prior_cancel) {
        s_cancel_requested = false;
    }
    s_last_logged_quarter = 0;   /* BUG-263 (1): every download logs its own quarters */
    s_etag[0] = '\0';            /* BUG-263 (4): a validator belongs to one body */
    s_etag_pending[0] = '\0';
    gettimeofday(&s_dl_start_time, NULL);
    /* Claim the engine before the task exists so no second start() can
     * slip in between task creation and its first instruction.  Cleared
     * by the task itself as its very last act. */
    s_task_active = true;

    xSemaphoreGive(s_mutex);

    /* Launch background task */
    BaseType_t ret = xTaskCreate(download_task, "fw_dl",
                                 DL_TASK_STACK, NULL, DL_TASK_PRIO, NULL);
    if (ret != pdPASS) {
        s_task_active = false;
        set_error("Failed to create download task.");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Download started: %s → slot 0x%x",
             s_request.firmware_name, s_request.target_slot);
    return ESP_OK;
}

void lamp_ota_download_get_status(lamp_ota_dl_status_t *status)
{
    if (status == NULL) return;

    if (s_mutex == NULL) {
        memset(status, 0, sizeof(*status));
        status->state = LAMP_OTA_DL_IDLE;
        return;
    }

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(status, &s_status, sizeof(*status));

    /* Compute elapsed time on-the-fly */
    if (s_status.state == LAMP_OTA_DL_CONNECTING ||
        s_status.state == LAMP_OTA_DL_DOWNLOADING ||
        s_status.state == LAMP_OTA_DL_VERIFYING) {
        struct timeval now;
        gettimeofday(&now, NULL);
        status->elapsed_sec = (int)(now.tv_sec - s_dl_start_time.tv_sec);
    }
    xSemaphoreGive(s_mutex);
}

bool lamp_ota_download_in_progress(void)
{
    if (s_mutex == NULL) return false;

    xSemaphoreTake(s_mutex, portMAX_DELAY);
    bool busy = busy_locked();
    xSemaphoreGive(s_mutex);
    return busy;
}

void lamp_ota_download_cancel(void)
{
    s_cancel_requested = true;
    ESP_LOGW(TAG, "Download cancel requested");
}

bool lamp_ota_download_cancel_pending(void)
{
    return s_cancel_requested;
}

void lamp_ota_download_reset_status(const char *firmware_name)
{
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
        if (s_mutex == NULL) return;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    if (busy_locked()) {
        xSemaphoreGive(s_mutex);
        return;
    }
    s_cancel_requested = false;   /* BUG-436: see the header */
    memset(&s_status, 0, sizeof(s_status));
    s_status.state = LAMP_OTA_DL_IDLE;
    if (firmware_name) {
        strncpy(s_status.firmware_name, firmware_name,
                sizeof(s_status.firmware_name) - 1);
    }
    xSemaphoreGive(s_mutex);
    ESP_LOGI(TAG, "Download status reset to IDLE for '%s'",
             firmware_name ? firmware_name : "(unknown)");
}

esp_err_t lamp_ota_download_report_failure(const char *fmt, ...)
{
    if (fmt == NULL) return ESP_ERR_INVALID_ARG;

    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
        if (s_mutex == NULL) return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    /* Same ownership rule as start(): while a task is active — including
     * the post-terminal cleanup window — its outcome is the truth and a
     * pre-start failure report must not overwrite it. */
    if (busy_locked()) {
        xSemaphoreGive(s_mutex);
        return ESP_ERR_INVALID_STATE;
    }
    s_status.state = LAMP_OTA_DL_ERROR;
    va_list args;
    va_start(args, fmt);
    vsnprintf(s_status.error_msg, sizeof(s_status.error_msg), fmt, args);
    va_end(args);
    xSemaphoreGive(s_mutex);

    ESP_LOGE(TAG, "Download error: %s", s_status.error_msg);
    event_log_write("ota", "Download error: %s", s_status.error_msg);
    return ESP_OK;
}
