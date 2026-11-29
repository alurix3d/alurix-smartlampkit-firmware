// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared Firmware Manifest Fetch (BUG-250)
 *
 * Extracted from the setup portal's fw_manifest.c — schema handling is
 * portal contract v1 and must stay byte-identical for portal callers.
 * See lamp_fw_manifest.h for the contract.
 */

#include "lamp_fw_manifest.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_mac.h"
#include "cJSON.h"
#include "lamp_err_str.h"

static const char *TAG = "fw-manifest";

/* BUG-343: the reason behind the last ESP_ERR_INVALID_RESPONSE. */
static const char *s_last_error = NULL;

const char *lamp_fw_manifest_last_error(void)
{
    return s_last_error;
}

/* BUG-273: a 64-char sha256 plus NUL must fit the entry field — the
 * validator below guarantees length 64, so this is the only place the
 * two can drift apart. */
_Static_assert(sizeof(((lamp_fw_manifest_entry_t *)0)->sha256) >= 65,
               "sha256 field must hold 64 hex chars + NUL");

/** BUG-273: exactly 64 lowercase/uppercase hex characters. */
static bool is_sha256_hex64(const char *s)
{
    size_t n = 0;
    for (; s[n] != '\0'; n++) {
        char c = s[n];
        bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                   (c >= 'A' && c <= 'F');
        if (!hex || n >= 64) return false;
    }
    return n == 64;
}

esp_err_t lamp_fw_manifest_parse(const char *json, lamp_fw_manifest_t *manifest)
{
    if (json == NULL || manifest == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(manifest, 0, sizeof(*manifest));
    s_last_error = NULL;

    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGE(TAG, "Manifest JSON parse failed");
        s_last_error = "Manifest JSON unparseable.";
        return ESP_ERR_INVALID_RESPONSE;
    }

    cJSON *firmwares = cJSON_GetObjectItem(root, "firmwares");
    if (!cJSON_IsArray(firmwares)) {
        ESP_LOGE(TAG, "Manifest missing 'firmwares' array");
        s_last_error = "Manifest missing firmwares list.";
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }

    int count = 0;
    cJSON *entry;
    cJSON_ArrayForEach(entry, firmwares) {
        if (count >= LAMP_FW_MANIFEST_MAX_ENTRIES) break;

        lamp_fw_manifest_entry_t *e = &manifest->entries[count];

        cJSON *name = cJSON_GetObjectItem(entry, "name");
        cJSON *version = cJSON_GetObjectItem(entry, "version");
        cJSON *slot = cJSON_GetObjectItem(entry, "slot");
        cJSON *url = cJSON_GetObjectItem(entry, "url");
        cJSON *sha256 = cJSON_GetObjectItem(entry, "sha256");
        cJSON *size = cJSON_GetObjectItem(entry, "size");

        /* BUG-273: fail CLOSED at the trust boundary. Every field of the
         * documented contract v1 entry {name, version, slot, url, sha256,
         * size} is load-bearing — without any of them the entry cannot
         * drive a verified install of the RIGHT firmware into the RIGHT
         * slot (mirrors lamp_fw_manifest_parse_runtime, which rejects
         * whole; here the per-entry skip semantics are kept so one bad
         * entry cannot take down the other firmwares). */
        const char *reject = NULL;
        if (!cJSON_IsString(name) || name->valuestring[0] == '\0') {
            reject = "Missing / empty name.";
        } else if (!cJSON_IsString(version) || version->valuestring[0] == '\0') {
            reject = "Missing / empty version.";
        } else if (!cJSON_IsString(slot) || slot->valuestring[0] == '\0') {
            reject = "Missing / empty slot.";
        } else if (!cJSON_IsString(url) ||
                   strncmp(url->valuestring, "https://", 8) != 0) {
            reject = "Missing or non-HTTPS URL.";
        } else if (!cJSON_IsString(sha256) ||
                   !is_sha256_hex64(sha256->valuestring)) {
            reject = "Missing / malformed sha256 (need 64 hex chars).";
        } else if (!cJSON_IsNumber(size) || !(size->valuedouble > 0) ||
                   size->valuedouble > (double)SIZE_MAX) {
            reject = "Missing / non-positive size.";
        }
        if (reject != NULL) {
            ESP_LOGW(TAG, "Rejecting manifest entry: %s", reject);
            continue;
        }

        strncpy(e->name, name->valuestring, sizeof(e->name) - 1);
        strncpy(e->version, version->valuestring, sizeof(e->version) - 1);
        strncpy(e->slot, slot->valuestring, sizeof(e->slot) - 1);
        strncpy(e->url, url->valuestring, sizeof(e->url) - 1);
        strncpy(e->sha256, sha256->valuestring, sizeof(e->sha256) - 1);
        e->size = (size_t)size->valuedouble;

        ESP_LOGI(TAG, "  %s v%s (%u bytes) → %s",
                 e->name, e->version, (unsigned int)e->size, e->slot);
        count++;
    }

    manifest->count = count;
    cJSON_Delete(root);
    ESP_LOGI(TAG, "Manifest parsed: %d firmware(s) available", count);
    return ESP_OK;
}

/* =========================================================================
 * Shared fetch mechanics (aggregate + runtime dialects)
 * ========================================================================= */

/** Event handler capturing the HTTP Date response header (runtime fetch). */
static esp_err_t date_capture_event_handler(esp_http_client_event_t *evt)
{
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->user_data != NULL &&
        evt->header_key != NULL && evt->header_value != NULL &&
        strcasecmp(evt->header_key, "Date") == 0) {
        int64_t *out = (int64_t *)evt->user_data;
        *out = lamp_http_date_to_epoch(evt->header_value);
        if (*out < 0) *out = 0;
    }
    return ESP_OK;
}

/**
 * Fetch a manifest body over HTTPS with the mandatory identity headers
 * (D5.4). Shared by the aggregate (portal contract v1) and runtime (D2.3)
 * fetches so the mechanics cannot drift apart.
 *
 * @param body            caller-provided buffer of LAMP_FW_MANIFEST_MAX_SIZE
 * @param server_time_out optional: epoch secs from the Date response
 *                        header (0 if absent/unparseable)
 */
static esp_err_t manifest_http_get(const char *manifest_url,
                                   const char *firmware_name,
                                   const char *firmware_version,
                                   char *body,
                                   int64_t *server_time_out)
{
    if (server_time_out != NULL) *server_time_out = 0;
    s_last_error = NULL;    /* a fetch failure is not a parse failure */

    esp_http_client_config_t config = {
        .url = manifest_url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 10000,
        .buffer_size = 1024,
        .event_handler = (server_time_out != NULL) ? date_capture_event_handler
                                                   : NULL,
        .user_data = server_time_out,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return ESP_ERR_NO_MEM;
    }

    /* Identity headers (portal contract v1, D5.4). The static host ignores
     * them; a future Worker may read them without any firmware change.
     * X-Version/X-Firmware come from the caller — each firmware compiles
     * its own version.h, which this shared component must not include. */
    uint8_t mac[6] = {0};
    char mac_str[18] = "00:00:00:00:00:00";
    if (esp_efuse_mac_get_default(mac) == ESP_OK) {
        snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    }
    esp_http_client_set_header(client, "X-Device-ID", mac_str);
    esp_http_client_set_header(client, "X-Version", firmware_version);
    esp_http_client_set_header(client, "X-Firmware", firmware_name);

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGE(TAG, "HTTP connect failed: %s", lamp_err_str(err, eb, sizeof(eb)));
        goto out;
    }

    /* > 0 only when the server sent Content-Length (0 when chunked or
     * close-delimited, where no truncation check is possible here). */
    int content_length = esp_http_client_fetch_headers(client);
    int status_code = esp_http_client_get_status_code(client);

    if (status_code != 200) {
        ESP_LOGE(TAG, "Manifest HTTP %d", status_code);
        err = ESP_ERR_HTTP_BASE + status_code;
        goto out;
    }

    /* Read the response body */
    int total_read = 0;
    int read_len = 0;
    while (total_read < LAMP_FW_MANIFEST_MAX_SIZE - 1) {
        read_len = esp_http_client_read(client, body + total_read,
                                        LAMP_FW_MANIFEST_MAX_SIZE - 1 - total_read);
        if (read_len <= 0) break;
        total_read += read_len;
    }
    /* SH-11: a failed read or a body cut short is a network failure
     * (ESP_FAIL, retried like any other), not "manifest JSON unparseable". */
    if (content_length > LAMP_FW_MANIFEST_MAX_SIZE - 1) {
        s_last_error = "Manifest too large.";
        err = ESP_ERR_INVALID_RESPONSE;
        goto out;
    }
    if (read_len < 0 || (content_length > 0 && total_read < content_length)) {
        ESP_LOGE(TAG, "Manifest read failed at %d/%d bytes",
                 total_read, content_length);
        err = ESP_FAIL;
        goto out;
    }
    body[total_read] = '\0';

    ESP_LOGI(TAG, "Manifest fetched: %d bytes", total_read);
    err = ESP_OK;

out:
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return err;
}

esp_err_t lamp_fw_manifest_fetch(const char *manifest_url,
                                 const char *firmware_name,
                                 const char *firmware_version,
                                 lamp_fw_manifest_t *manifest)
{
    /* Identity headers are mandatory (D5.4) — a NULL name/version would
     * silently ship a fetch without them, which no caller should do. */
    if (manifest_url == NULL || manifest == NULL ||
        firmware_name == NULL || firmware_version == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(manifest, 0, sizeof(*manifest));

    /* Allocate buffer for HTTP response body */
    char *body = malloc(LAMP_FW_MANIFEST_MAX_SIZE);
    if (body == NULL) {
        ESP_LOGE(TAG, "Failed to allocate manifest buffer");
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = manifest_http_get(manifest_url, firmware_name,
                                      firmware_version, body, NULL);
    if (err == ESP_OK) {
        err = lamp_fw_manifest_parse(body, manifest);
    }

    free(body);
    return err;
}

/* =========================================================================
 * Runtime (per-firmware) manifest — schema D2.3 (BUG-11)
 * ========================================================================= */

esp_err_t lamp_fw_manifest_parse_runtime(const char *json,
                                         lamp_fw_runtime_manifest_t *out)
{
    if (json == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(out, 0, sizeof(*out));
    s_last_error = NULL;

    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGE(TAG, "Runtime manifest JSON parse failed");
        s_last_error = "Manifest JSON unparseable.";
        return ESP_ERR_INVALID_RESPONSE;
    }

    cJSON *name = cJSON_GetObjectItem(root, "name");
    cJSON *version = cJSON_GetObjectItem(root, "version");
    cJSON *url = cJSON_GetObjectItem(root, "url");
    cJSON *sha256 = cJSON_GetObjectItem(root, "sha256");
    cJSON *size = cJSON_GetObjectItem(root, "size");
    cJSON *summary = cJSON_GetObjectItem(root, "summary");
    cJSON *released_at = cJSON_GetObjectItem(root, "released_at");

    /* name, version, url, sha256(64) and size are load-bearing: without
     * any of them the entry cannot drive a verified install of the RIGHT
     * firmware (§6; the caller matches name against its own — a verified
     * hash of the wrong image is still the wrong image). Reject whole
     * rather than surface an update that can never be applied. The
     * checks are split only so the recorded reason names the field
     * (BUG-343) — the verdict is unchanged. */
    const char *reject = NULL;
    if (!cJSON_IsString(name) || name->valuestring[0] == '\0') {
        reject = "Manifest missing name.";
    } else if (!cJSON_IsString(version) || version->valuestring[0] == '\0') {
        reject = "Manifest missing version.";
    } else if (!cJSON_IsString(url) || url->valuestring[0] == '\0') {
        /* No scheme rule here: the install path's fw_update_install_url_allowed()
         * owns that policy, and test-API builds deliberately accept the BUG-254
         * bench fixture's http:// URLs. */
        reject = "Manifest missing URL.";
    } else if (!cJSON_IsString(sha256) ||
               !is_sha256_hex64(sha256->valuestring)) {
        reject = "Manifest missing sha256.";
    } else if (!cJSON_IsNumber(size) || !(size->valuedouble > 0) ||
               size->valuedouble > (double)SIZE_MAX) {
        reject = "Manifest missing size.";
    }
    if (reject != NULL) {
        ESP_LOGE(TAG, "Runtime manifest rejected: %s", reject);
        s_last_error = reject;
        cJSON_Delete(root);
        return ESP_ERR_INVALID_RESPONSE;
    }

    strncpy(out->name, name->valuestring, sizeof(out->name) - 1);
    strncpy(out->version, version->valuestring, sizeof(out->version) - 1);
    strncpy(out->url, url->valuestring, sizeof(out->url) - 1);
    strncpy(out->sha256, sha256->valuestring, sizeof(out->sha256) - 1);
    out->size = (size_t)size->valuedouble;
    if (cJSON_IsString(summary))
        strncpy(out->summary, summary->valuestring, sizeof(out->summary) - 1);
    if (cJSON_IsString(released_at))
        strncpy(out->released_at, released_at->valuestring,
                sizeof(out->released_at) - 1);

    cJSON_Delete(root);
    ESP_LOGI(TAG, "Runtime manifest parsed: %s v%s (%u bytes)",
             out->name, out->version, (unsigned int)out->size);
    return ESP_OK;
}

esp_err_t lamp_fw_manifest_fetch_runtime(const char *manifest_url,
                                         const char *firmware_name,
                                         const char *firmware_version,
                                         lamp_fw_runtime_manifest_t *out)
{
    if (manifest_url == NULL || out == NULL ||
        firmware_name == NULL || firmware_version == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(out, 0, sizeof(*out));

    char *body = malloc(LAMP_FW_MANIFEST_MAX_SIZE);
    if (body == NULL) {
        ESP_LOGE(TAG, "Failed to allocate manifest buffer");
        return ESP_ERR_NO_MEM;
    }

    int64_t server_time = 0;
    esp_err_t err = manifest_http_get(manifest_url, firmware_name,
                                      firmware_version, body, &server_time);
    if (err == ESP_OK) {
        err = lamp_fw_manifest_parse_runtime(body, out);
        if (err == ESP_OK) {
            out->server_time = server_time;
        }
    }

    free(body);
    return err;
}

/* =========================================================================
 * HTTP Date parsing (pure)
 * ========================================================================= */

/** Days from 1970-01-01 to year-month-day (Howard Hinnant's algorithm). */
static int64_t days_from_civil(int y, int m, int d)
{
    y -= (m <= 2);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);                          /* [0, 399] */
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1; /* [0, 365] */
    int64_t doe = (int64_t)yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int64_t lamp_http_date_to_epoch(const char *imf_fixdate)
{
    if (imf_fixdate == NULL) return -1;

    /* "Tue, 25 Aug 2026 17:00:00 GMT" */
    char weekday[4] = {0}, month[4] = {0}, zone[4] = {0};
    int day = 0, year = 0, hh = -1, mm = -1, ss = -1;
    if (sscanf(imf_fixdate, "%3s, %d %3s %d %d:%d:%d %3s",
               weekday, &day, month, &year, &hh, &mm, &ss, zone) != 8) {
        return -1;
    }

    static const char *months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                     "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int mon = -1;
    for (int i = 0; i < 12; i++) {
        if (strcmp(month, months[i]) == 0) { mon = i + 1; break; }
    }
    if (mon < 0) return -1;
    if (strcmp(zone, "GMT") != 0 && strcmp(zone, "UTC") != 0) return -1;
    if (day < 1 || day > 31 || year < 1970 || year > 9999) return -1;
    if (hh < 0 || hh > 23 || mm < 0 || mm > 59 || ss < 0 || ss > 60) return -1;

    return days_from_civil(year, mon, day) * 86400LL +
           hh * 3600LL + mm * 60LL + ss;
}

const lamp_fw_manifest_entry_t *lamp_fw_manifest_find(const lamp_fw_manifest_t *manifest,
                                                      const char *fw_name)
{
    if (manifest == NULL || fw_name == NULL) return NULL;

    for (int i = 0; i < manifest->count; i++) {
        if (strcmp(manifest->entries[i].name, fw_name) == 0) {
            return &manifest->entries[i];
        }
    }
    return NULL;
}
