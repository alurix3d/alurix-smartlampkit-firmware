// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Update REST API (BUG-11 / BUG-31)
 *
 * See api_update.h for the surface. All handlers are additive; nothing in
 * the pre-existing REST API changes shape.
 */

#include "api_update.h"
#include "fw_update_check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_log.h"
#include "cJSON.h"

#include "lamp_ota_download.h"
#include "lamp_err_str.h"
#include "event_log.h"

static const char *TAG = "api-update";

/* ---------------------------------------------------------------------- */

static const char *check_state_name(fw_upd_check_state_t s)
{
    switch (s) {
    case FW_UPD_CHECK_CHECKING: return "checking";
    case FW_UPD_CHECK_OK:       return "ok";
    case FW_UPD_CHECK_FAILED:   return "error";
    case FW_UPD_CHECK_IDLE:
    default:                    return "idle";
    }
}

static const char *dl_state_name(lamp_ota_dl_state_t s)
{
    switch (s) {
    case LAMP_OTA_DL_CONNECTING:  return "connecting";
    case LAMP_OTA_DL_DOWNLOADING: return "downloading";
    case LAMP_OTA_DL_VERIFYING:   return "verifying";
    case LAMP_OTA_DL_COMPLETE:    return "complete";
    case LAMP_OTA_DL_ERROR:       return "error";
    case LAMP_OTA_DL_IDLE:
    default:                      return "idle";
    }
}

/** Build the status document shared by every update endpoint's response. */
static cJSON *build_status_json(void)
{
    fw_update_status_t st;
    fw_update_get_status(&st);

    lamp_ota_dl_status_t dl;
    lamp_ota_download_get_status(&dl);

    cJSON *root = cJSON_CreateObject();

    char cur[32];
    fw_update_current_version(cur, sizeof(cur));
    cJSON_AddStringToObject(root, "current_version", cur);

    cJSON_AddStringToObject(root, "check_state", check_state_name(st.check_state));
    cJSON_AddNumberToObject(root, "last_check", (double)st.last_check);
    if (st.last_check > 0) {
        int64_t age = (int64_t)time(NULL) - st.last_check;
        cJSON_AddNumberToObject(root, "last_check_age_sec",
                                (double)(age >= 0 ? age : 0));
    } else {
        cJSON_AddNumberToObject(root, "last_check_age_sec", -1);
    }

    cJSON_AddBoolToObject(root, "update_available", st.update_available);
    cJSON_AddBoolToObject(root, "banner", st.banner);
    cJSON_AddStringToObject(root, "dismissed_version", st.dismissed);
    if (st.check_state == FW_UPD_CHECK_FAILED) {
        cJSON_AddStringToObject(root, "error", st.last_error);
    }

    if (st.update_available) {
        cJSON *avail = cJSON_CreateObject();
        cJSON_AddStringToObject(avail, "version", st.manifest.version);
        cJSON_AddStringToObject(avail, "summary", st.manifest.summary);
        cJSON_AddStringToObject(avail, "released_at", st.manifest.released_at);
        cJSON_AddNumberToObject(avail, "size", (double)st.manifest.size);
        cJSON_AddItemToObject(root, "available", avail);
    }

    cJSON *install = cJSON_CreateObject();
    cJSON_AddStringToObject(install, "state", dl_state_name(dl.state));
    cJSON_AddNumberToObject(install, "progress_pct", dl.progress_pct);
    cJSON_AddNumberToObject(install, "bytes_downloaded", (double)dl.bytes_downloaded);
    cJSON_AddNumberToObject(install, "bytes_total", (double)dl.bytes_total);
    cJSON_AddNumberToObject(install, "retry_count", dl.retry_count);
    /* BUG-344 / BUG-347: why the last retry happened, and how long the
     * transfer has been running — both additive to the status contract. */
    cJSON_AddStringToObject(install, "retry_cause", dl.retry_cause);
    cJSON_AddNumberToObject(install, "elapsed_sec", dl.elapsed_sec);
    if (dl.state == LAMP_OTA_DL_ERROR) {
        cJSON_AddStringToObject(install, "error", dl.error_msg);
    }
    cJSON_AddItemToObject(root, "install", install);

    cJSON_AddBoolToObject(root, "reboot_pending", st.reboot_pending);

    return root;
}

/* ---------------------------------------------------------------------- *
 * Core functions (transport-neutral — see api_route_match.h)
 * ---------------------------------------------------------------------- */

/* GET /api/update/status */
int api_core_get_update_status(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;
    out->json = build_status_json();
    return 200;
}

/* POST /api/update/check  — body optional: {"force": true} */
int api_core_post_update_check(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;

    bool force = cJSON_IsTrue(cJSON_GetObjectItem((cJSON *)body, "force"));

    bool started = false;
    esp_err_t err = fw_update_request_check(force, &started);
    if (err != ESP_OK) {
        /* BUG-343: the literal is the API contract; the code goes to the
         * surfaces a tester can send back. */
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGE(TAG, "Check start failed: %s", lamp_err_str(err, eb, sizeof(eb)));
        event_log_write("update", "Check could not start: %s",
                        lamp_err_str(err, eb, sizeof(eb)));
        out->err = "Could not start update check";
        return 500;
    }

    cJSON *root = build_status_json();
    cJSON_AddBoolToObject(root, "started", started);
    out->json = root;
    return 200;
}

/* POST /api/update/dismiss  — {"version": "X.Y.Z"} */
int api_core_post_update_dismiss(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;

    if (body == NULL) {
        out->err = "Missing body";
        return 400;
    }

    cJSON *ver = cJSON_GetObjectItem((cJSON *)body, "version");
    if (!cJSON_IsString(ver)) {
        out->err = "Missing 'version'";
        return 400;
    }

    if (fw_update_dismiss(ver->valuestring) != ESP_OK) {
        out->err = "Invalid version (expected X.Y.Z)";
        return 400;
    }

    out->json = build_status_json();
    return 200;
}

/* POST /api/update/cancel (BUG-347) */
int api_core_post_update_cancel(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    if (!lamp_ota_download_in_progress()) {
        cJSON *root = build_status_json();
        cJSON_AddStringToObject(root, "status", "rejected");
        out->json = root;
        return 409;
    }

    /* custom-wifi persists no resume intent (unlike the portal's dl_pend),
     * so the engine's cancel flag is the whole of it. */
    lamp_ota_download_cancel();
    event_log_write("update", "Install canceled by user");

    cJSON *root = build_status_json();
    cJSON_AddStringToObject(root, "status", "cancelling");
    out->json = root;
    return 200;
}

/* POST /api/update/install */
int api_core_post_update_install(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    esp_err_t err = fw_update_start_install();

    if (err == ESP_ERR_INVALID_STATE) {
        /* No update available, or a download is already running. Answers with
         * the status document, not an error envelope — a 4xx that carries a
         * body the transport passes through unchanged. */
        cJSON *root = build_status_json();
        cJSON_AddStringToObject(root, "status", "rejected");
        out->json = root;
        return 409;
    }
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGE(TAG, "Install start failed: %s", lamp_err_str(err, eb, sizeof(eb)));
        out->err = "Could not start install";
        return 500;
    }

    cJSON *root = build_status_json();
    cJSON_AddStringToObject(root, "status", "installing");
    out->json = root;
    return 200;
}
