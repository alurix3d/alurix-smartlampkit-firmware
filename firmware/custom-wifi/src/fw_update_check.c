// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Custom Wi-Fi OTA Update Client
 * (BUG-11, BUG-142, BUG-143, BUG-31 backend; BUG-18 thermal-dim hooks)
 *
 * See fw_update_check.h for the contract and docs/ota-architecture.md
 * §3.2 for the spec (manifest D2.3, UX flow D6, privacy).
 */

#include "fw_update_check.h"
#include "fw_update_policy.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "nvs.h"

#include "lamp_nvs.h"
#include "lamp_version_compare.h"
#include "lamp_fw_manifest.h"
#include "lamp_ota_download.h"
#include "lamp_err_str.h"
#include "effects_engine.h"
#include "event_log.h"

#include "version.h"
#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "unknown"
#endif

static const char *TAG = "fw-update";

#define FW_UPDATE_FIRMWARE_NAME   "custom-wifi"

/** Failed automatic checks retry no sooner than this (in-RAM; a manual
 *  check bypasses it). Keeps a flaky CDN from being re-fetched on every
 *  page refresh without burning the persisted daily slot on a failure. */
#define FW_UPDATE_FAIL_BACKOFF_SEC 300

/** Transfer-time LED cap (REQ §10.4: ≤20% while flash writes stall the CPU). */
#define FW_UPDATE_TRANSFER_CAP 0.20f

/* ---------------------------------------------------------------------- */

static SemaphoreHandle_t s_mutex;
static fw_update_status_t s_status;     /* guarded by s_mutex */
static bool s_check_running;            /* guarded by s_mutex */
static bool s_offer_restored;           /* banner offer restored from NVS
                                         * (version/summary only — no
                                         * url/sha256, so NOT installable
                                         * until a fresh check succeeds) */
static bool s_restored_check_pending;   /* BUG-355: one cap-exempt check owed
                                         * to this boot's restored offer */
static int64_t s_last_attempt_uptime;   /* uptime secs of last auto attempt */
static int64_t s_build_epoch;           /* __DATE__ → epoch (Date clamp) */
static const esp_partition_t *s_install_target;  /* set at install start */
static char s_installing_version[32];   /* version being installed */

static void lock(void)   { xSemaphoreTake(s_mutex, portMAX_DELAY); }
static void unlock(void) { xSemaphoreGive(s_mutex); }

static int64_t uptime_sec(void)
{
    return esp_timer_get_time() / 1000000LL;
}

/* ---------------------------------------------------------------------- *
 * Persistence
 * ---------------------------------------------------------------------- */

static void persist_last_check(int64_t epoch)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_i64(h, NVS_KEY_UPD_LAST_CHECK, epoch);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void persist_dismissed(const char *version)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, NVS_KEY_UPD_DISMISSED, version);
        nvs_commit(h);
        nvs_close(h);
    }
}

/** Persist (or, with NULL version, clear) the last seen update offer so
 *  the banner survives a reboot inside the daily-cap window (D6.2). */
static void persist_seen_offer(const char *version, const char *summary)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h) != ESP_OK) return;
    if (version != NULL) {
        nvs_set_str(h, NVS_KEY_UPD_SEEN_VER, version);
        nvs_set_str(h, NVS_KEY_UPD_SEEN_SUM, summary ? summary : "");
    } else {
        nvs_erase_key(h, NVS_KEY_UPD_SEEN_VER);
        nvs_erase_key(h, NVS_KEY_UPD_SEEN_SUM);
    }
    nvs_commit(h);
    nvs_close(h);
}

/* ---------------------------------------------------------------------- *
 * Check task
 * ---------------------------------------------------------------------- */

static void recompute_banner_locked(void)
{
    /* The offer is valid from a fresh successful check, or restored from
     * NVS after a reboot (D6.2 — a power blip inside the daily-cap
     * window must not hide an undismissed banner). Either way it only
     * counts while strictly newer than the RUNNING firmware. */
    bool offer_known = (s_status.check_state == FW_UPD_CHECK_OK) ||
                       s_offer_restored;
    s_status.update_available =
        offer_known &&
        lamp_version_is_newer(s_status.manifest.version, FIRMWARE_VERSION);
    s_status.banner =
        s_status.update_available &&
        fw_update_banner_visible(s_status.manifest.version, FIRMWARE_VERSION,
                                 s_status.dismissed[0] ? s_status.dismissed
                                                       : NULL);
}

static void check_task(void *arg)
{
    (void)arg;

    lamp_fw_runtime_manifest_t manifest;
    esp_err_t err = lamp_fw_manifest_fetch_runtime(
        CONFIG_SMARTLAMP_UPDATE_MANIFEST_URL,
        FW_UPDATE_FIRMWARE_NAME, FIRMWARE_VERSION, &manifest);

    /* BUG-343: the cause as a beta tester can send it back. The parser's
     * own reason wins for a schema rejection; every other code goes
     * through lamp_err_str() ("HTTP 404", "TLS handshake failed", …) —
     * esp_err_to_name() is compiled out of this firmware and would print
     * "UNKNOWN ERROR" for all of them. */
    char err_buf[LAMP_ERR_STR_LEN];
    const char *why = NULL;
    if (err != ESP_OK) {
        why = lamp_fw_manifest_last_error();
        if (why == NULL) why = lamp_err_str(err, err_buf, sizeof(err_buf));
    }

    /* The runtime manifest names its firmware, and this device installs
     * only its own. A verified hash of the WRONG image is still the wrong
     * image — refuse the whole manifest (name is a required field of the
     * runtime schema; parse already rejects an absent/empty one). */
    if (err == ESP_OK &&
        strcmp(manifest.name, FW_UPDATE_FIRMWARE_NAME) != 0) {
        event_log_write("update", "Check rejected: manifest is for '%s', "
                        "not " FW_UPDATE_FIRMWARE_NAME, manifest.name);
        err = ESP_ERR_INVALID_RESPONSE;
        why = "manifest is for a different firmware";
    }

    if (err == ESP_OK) {
        /* Clock anchor: the CDN's Date header is the device's only time
         * source (deliberately no NTP — §3.2 privacy). Sanity-clamp it
         * against the build date first (a poisoned far-future Date would
         * wedge the forward-only clock and the daily cap), then only
         * ever move the clock forward. */
        int64_t anchored = fw_update_clamp_server_time(manifest.server_time,
                                                       s_build_epoch);
        if (anchored > 0) {
            int64_t now = (int64_t)time(NULL);
            if (anchored > now) {
                struct timeval tv = { .tv_sec = anchored, .tv_usec = 0 };
                settimeofday(&tv, NULL);
            }
        }

        int64_t now = (int64_t)time(NULL);

        lock();
        s_status.manifest = manifest;
        s_status.check_state = FW_UPD_CHECK_OK;
        s_status.last_error[0] = '\0';
        s_status.last_check = now;
        s_offer_restored = false;       /* fresh manifest supersedes it */
        recompute_banner_locked();
        bool avail = s_status.update_available;
        unlock();

        persist_last_check(now);
        if (avail) {
            /* D6.2: the offer must survive a reboot inside the cap
             * window. Summary persisted truncated to its NVS budget
             * (the explicit precision makes the truncation deliberate). */
            char sum[96];
            snprintf(sum, sizeof(sum), "%.95s", manifest.summary);
            persist_seen_offer(manifest.version, sum);
        } else {
            /* No update (or a rollback re-pointed prod): a stale
             * persisted offer must not resurface on the next boot. */
            persist_seen_offer(NULL, NULL);
        }
        event_log_write("update", "Check ok: latest=%s running=%s -> %s",
                        manifest.version, FIRMWARE_VERSION,
                        avail ? "update available" : "up to date");
    } else {
        lock();
        s_status.check_state = FW_UPD_CHECK_FAILED;
        snprintf(s_status.last_error, sizeof(s_status.last_error),
                 "Update check failed: %s", why);
        recompute_banner_locked();
        unlock();

        /* Our own CDN URL — fine to log; never SSIDs/IPs (§5 privacy). */
        event_log_write("update", "Check failed: %s", why);
    }

    lock();
    s_check_running = false;
    unlock();
    vTaskDelete(NULL);
}

/* ---------------------------------------------------------------------- *
 * Install callbacks (shared download engine)
 * ---------------------------------------------------------------------- */

static void install_transfer_start_cb(void)
{
    /* REQ §10.4 / BUG-18: flash writes stall the CPU while lit LEDs keep
     * heating — cap the render brightness for the duration. */
    effects_engine_set_transfer_cap(FW_UPDATE_TRANSFER_CAP);
    event_log_write("update", "Transfer started - LEDs capped to %d%%",
                    (int)(FW_UPDATE_TRANSFER_CAP * 100.0f));
}

static void install_transfer_end_cb(void)
{
    /* Fired by the engine on EVERY terminal outcome (success, error,
     * cancel), so a failed download always restores the lamp. */
    effects_engine_set_transfer_cap(1.0f);
    event_log_write("update", "Transfer ended - LED cap restored");
}

static void reboot_task(void *arg)
{
    (void)arg;
    /* Give the UI a beat to observe COMPLETE / reboot_pending. */
    vTaskDelay(pdMS_TO_TICKS(2000));
    esp_restart();
}

static void install_verified_cb(void)
{
    /* The image in the inactive slot is fully downloaded and SHA-256 +
     * size verified (BUG-142). Point the bootloader at it and reboot; the
     * 30 s boot validation (lamp_boot_validate, BUG-140) rolls back
     * automatically if the new image misbehaves (D6.4/D6.5). */
    esp_err_t err = esp_ota_set_boot_partition(s_install_target);
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGE(TAG, "esp_ota_set_boot_partition(%s) failed: %s",
                 s_install_target ? s_install_target->label : "?",
                 lamp_err_str(err, eb, sizeof(eb)));
        event_log_write("update", "Install verified but boot switch failed: %s",
                        lamp_err_str(err, eb, sizeof(eb)));
        return;
    }

    event_log_write("update", "Installed v%s to %s - rebooting to validate",
                    s_installing_version, s_install_target->label);

    lock();
    s_status.reboot_pending = true;
    unlock();

    if (xTaskCreate(reboot_task, "upd_reboot", 2048, NULL, 3, NULL) != pdPASS) {
        /* Last resort: reboot inline (we are in the download task). */
        vTaskDelay(pdMS_TO_TICKS(2000));
        esp_restart();
    }
}

/* ---------------------------------------------------------------------- *
 * Public API
 * ---------------------------------------------------------------------- */

esp_err_t fw_update_init(void)
{
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
        if (s_mutex == NULL) return ESP_ERR_NO_MEM;
    }

    memset(&s_status, 0, sizeof(s_status));
    s_status.check_state = FW_UPD_CHECK_IDLE;
    s_offer_restored = false;

    s_build_epoch = fw_update_parse_build_date(__DATE__);
    if (s_build_epoch < 0) {
        ESP_LOGW(TAG, "Unparseable __DATE__ '%s' — Date clamp upper bound off",
                 __DATE__);
        s_build_epoch = 0;
    }

    char seen_ver[16] = "";
    char seen_sum[96] = "";
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &h) == ESP_OK) {
        /* All four keys are schema-v2 additions — key-not-found is the
         * natural "never checked / nothing dismissed / nothing seen"
         * default. */
        nvs_get_i64(h, NVS_KEY_UPD_LAST_CHECK, &s_status.last_check);
        size_t len = sizeof(s_status.dismissed);
        nvs_get_str(h, NVS_KEY_UPD_DISMISSED, s_status.dismissed, &len);
        len = sizeof(seen_ver);
        nvs_get_str(h, NVS_KEY_UPD_SEEN_VER, seen_ver, &len);
        len = sizeof(seen_sum);
        nvs_get_str(h, NVS_KEY_UPD_SEEN_SUM, seen_sum, &len);
        nvs_close(h);
    }

    /* A poisoned or truncation-inverted stamp must not wedge the cap —
     * apply the same plausibility clamp the Date anchor gets. */
    if (fw_update_clamp_server_time(s_status.last_check, s_build_epoch) == 0) {
        s_status.last_check = 0;
    }

    /* Clock bootstrap: without NTP the clock starts at the 1970 epoch on
     * every boot. Restore it to the persisted last-check stamp (a lower
     * bound on real time, anchored to the CDN's Date header) so the daily
     * cap keeps holding across reboots instead of resetting. */
    if (s_status.last_check > 0 && (int64_t)time(NULL) < s_status.last_check) {
        struct timeval tv = { .tv_sec = s_status.last_check, .tv_usec = 0 };
        settimeofday(&tv, NULL);
    }

    /* D6.2: restore a previously seen, still-relevant offer so the
     * banner survives a reboot inside the daily-cap window. Version and
     * summary only — no url/sha256, so it is banner state, never
     * install input (the install gate requires a fresh check; the UI
     * runs a forced check before installing from a restored offer). */
    if (seen_ver[0] != '\0' &&
        lamp_version_is_newer(seen_ver, FIRMWARE_VERSION)) {
        snprintf(s_status.manifest.version, sizeof(s_status.manifest.version),
                 "%s", seen_ver);
        snprintf(s_status.manifest.summary, sizeof(s_status.manifest.summary),
                 "%s", seen_sum);
        s_offer_restored = true;
        s_restored_check_pending = true;   /* BUG-355 */
        recompute_banner_locked();  /* single-threaded at init */
    }

    ESP_LOGI(TAG, "Update client ready (last check: %lld, dismissed: '%s', "
             "restored offer: '%s')",
             (long long)s_status.last_check, s_status.dismissed,
             s_offer_restored ? seen_ver : "");
    return ESP_OK;
}

esp_err_t fw_update_request_check(bool force, bool *started)
{
    if (started) *started = false;
    if (s_mutex == NULL) return ESP_ERR_INVALID_STATE;

    lock();
    if (s_check_running) {
        unlock();
        return ESP_OK;              /* already in flight — poll status */
    }

    if (!force) {
        /* D6.1: automatic (web-UI-open) checks are capped at once per
         * day, persisted across reboots; failures back off in RAM. The
         * one exemption is BUG-355's boot check for a restored offer. */
        if (!fw_update_auto_check_allowed((int64_t)time(NULL),
                                          s_status.last_check,
                                          s_restored_check_pending)) {
            unlock();
            return ESP_OK;
        }
        if (s_last_attempt_uptime > 0 &&
            (uptime_sec() - s_last_attempt_uptime) < FW_UPDATE_FAIL_BACKOFF_SEC) {
            unlock();
            return ESP_OK;
        }
    }

    s_check_running = true;
    s_status.check_state = FW_UPD_CHECK_CHECKING;
    s_last_attempt_uptime = uptime_sec();
    s_restored_check_pending = false;      /* the exemption is spent */
    unlock();

    /* TLS via the certificate bundle needs far more stack than an httpd
     * handler owns — hence a dedicated short-lived task. */
    if (xTaskCreate(check_task, "upd_check", 12288, NULL, 3, NULL) != pdPASS) {
        lock();
        s_check_running = false;
        s_status.check_state = FW_UPD_CHECK_FAILED;
        snprintf(s_status.last_error, sizeof(s_status.last_error),
                 "Update check failed: no memory for task");
        unlock();
        return ESP_ERR_NO_MEM;
    }

    if (started) *started = true;
    return ESP_OK;
}

void fw_update_on_network_ready(void)
{
    if (s_mutex == NULL) return;
    lock();
    bool wanted = s_restored_check_pending;
    unlock();
    if (!wanted) return;

    event_log_write("update", "Restored offer pending - checking at boot");
    bool started = false;
    fw_update_request_check(false, &started);
    if (!started) {
        ESP_LOGW(TAG, "Boot check for the restored offer did not start");
    }
}

void fw_update_get_status(fw_update_status_t *out)
{
    if (out == NULL) return;
    if (s_mutex == NULL) {
        memset(out, 0, sizeof(*out));
        return;
    }
    lock();
    *out = s_status;
    unlock();
}

esp_err_t fw_update_dismiss(const char *version)
{
    if (s_mutex == NULL) return ESP_ERR_INVALID_STATE;

    lamp_semver_t parsed;
    if (version == NULL || strlen(version) >= sizeof(s_status.dismissed) ||
        !lamp_version_parse(version, &parsed)) {
        return ESP_ERR_INVALID_ARG;
    }

    lock();
    snprintf(s_status.dismissed, sizeof(s_status.dismissed), "%s", version);
    recompute_banner_locked();
    unlock();

    persist_dismissed(version);
    event_log_write("update", "Update v%s dismissed", version);
    return ESP_OK;
}

esp_err_t fw_update_start_install(void)
{
    if (s_mutex == NULL) return ESP_ERR_INVALID_STATE;

    /* The whole entry — gate check, status reset, engine start — runs
     * under one mutex hold. Without it, two concurrent installs race:
     * B passes the in-progress check before A's task registers, and B's
     * reset_status memsets A's live transfer status. (The engine's own
     * task-active guard already prevents a second *task*; this closes
     * the status-clobber.) The engine callbacks that take this same
     * mutex run from the download task long after we return. */
    lock();

    /* All four hard refusals — including the pre-reboot window after a
     * verified install (reboot_pending), where the engine sits idle but
     * otadata already points at the freshly written slot: a second
     * install would erase that very slot (host-tested gate). */
    if (!fw_update_install_allowed(s_status.check_state == FW_UPD_CHECK_OK,
                                   s_status.update_available,
                                   s_status.reboot_pending,
                                   lamp_ota_download_in_progress())) {
        unlock();
        return ESP_ERR_INVALID_STATE;
    }
    lamp_fw_runtime_manifest_t manifest = s_status.manifest;

    /* BUG-143: this channel is HTTPS-only in production — TLS via the
     * embedded certificate bundle. Test-API builds additionally accept
     * plain http:// so the BUG-254 bench fault-injection fixture can
     * serve installs; the test API can never ship (check_shipped_config
     * rejects it), so neither can the relaxation. Policy is pure and
     * host-tested (fw_update_policy.c). */
#if CONFIG_SMARTLAMP_TEST_API
    const bool allow_http = true;
#else
    const bool allow_http = false;
#endif
    if (!fw_update_install_url_allowed(manifest.url, allow_http)) {
        unlock();
        event_log_write("update", "Install refused: manifest URL scheme "
                        "not allowed by policy");
        return ESP_ERR_INVALID_ARG;
    }

    /* Always the INACTIVE slot — the running partition is never written
     * (ota-architecture §5). esp_ota_get_next_update_partition also
     * guarantees the chip-type/image sanity checks run on esp_ota_begin. */
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (target == NULL) {
        unlock();
        event_log_write("update", "Install refused: no inactive OTA slot");
        return ESP_ERR_NOT_FOUND;
    }
    s_install_target = target;
    snprintf(s_installing_version, sizeof(s_installing_version), "%s",
             manifest.version);

    lamp_ota_download_reset_status(FW_UPDATE_FIRMWARE_NAME);

    lamp_ota_download_request_t req = {
        .url = manifest.url,
        .expected_sha256 = manifest.sha256,     /* 64 chars, parse-enforced */
        .expected_size = manifest.size,
        .target_slot = target->subtype,
        .firmware_name = FW_UPDATE_FIRMWARE_NAME,
        .pre_download_cb = NULL,                /* STA stays up */
        .post_any_cb = NULL,
        .transfer_start_cb = install_transfer_start_cb,
        .transfer_end_cb = install_transfer_end_cb,
        .on_verified_cb = install_verified_cb,
    };

    esp_err_t err = lamp_ota_download_start(&req);
    unlock();

    if (err == ESP_OK) {
        event_log_write("update", "Install started: v%s -> %s",
                        manifest.version, target->label);
    } else {
        /* BUG-344: the refusal used to persist nothing — the UI showed
         * "Could not start install" and /api/log had no trace of it. */
        char eb[LAMP_ERR_STR_LEN];
        event_log_write("update", "Install could not start: %s",
                        lamp_err_str(err, eb, sizeof(eb)));
    }
    return err;
}

void fw_update_current_version(char *buf, size_t buf_size)
{
    if (buf == NULL || buf_size == 0) return;
    lamp_semver_t v;
    if (lamp_version_parse(FIRMWARE_VERSION, &v)) {
        snprintf(buf, buf_size, "%d.%d.%d", v.major, v.minor, v.patch);
    } else {
        snprintf(buf, buf_size, "%s", FIRMWARE_VERSION);
    }
}
