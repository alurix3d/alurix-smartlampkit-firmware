// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared Firmware Manifest Fetch (BUG-250)
 *
 * Fetches the firmware manifest JSON from the OTA server and parses
 * it to determine available firmware versions and download URLs.
 *
 * Extracted from the setup portal's fw_manifest.c. The schema handled
 * here is portal contract v1 (D5.1 in docs/ota-architecture.md) and is
 * frozen into every shipped device: up to 4 entries of
 * {name, version, slot, url, sha256, size}, total manifest ≤ 4 KB.
 *
 * Identity headers (D5.4) are MANDATORY and sent on every fetch:
 *   X-Device-ID: <efuse MAC>
 *   X-Version:   <caller's firmware version>
 *   X-Firmware:  <caller's firmware name>
 * The firmware name/version are parameters: each firmware compiles its
 * own version.h, and this shared component must not include any of them.
 * A NULL name or version is rejected (ESP_ERR_INVALID_ARG) rather than
 * silently fetching without identity headers.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define LAMP_FW_MANIFEST_MAX_ENTRIES 4

/** Maximum manifest JSON size, including NUL (contract v1: ≤ 4 KB). */
#define LAMP_FW_MANIFEST_MAX_SIZE 4096

/** A single firmware entry from the manifest. */
typedef struct {
    char name[32];      /**< e.g., "custom-wifi", "esphome", "zigbee" */
    char version[32];   /**< e.g., "1.2.3" */
    char slot[16];      /**< e.g., "ota_0", "ota_1" */
    char url[256];      /**< HTTPS download URL */
    char sha256[65];    /**< Expected SHA-256 hex string */
    size_t size;        /**< Expected binary size in bytes */
} lamp_fw_manifest_entry_t;

/** Parsed firmware manifest. */
typedef struct {
    lamp_fw_manifest_entry_t entries[LAMP_FW_MANIFEST_MAX_ENTRIES];
    int count;
} lamp_fw_manifest_t;

/**
 * Parse a manifest JSON document (contract v1 schema).
 *
 * FAIL-CLOSED contract (BUG-273): an entry is accepted only when ALL of
 * the documented contract v1 fields are present and valid — non-empty
 * string "name", "version" and "slot", a string "url" beginning with
 * "https://", a "sha256" of exactly 64 hex characters, and a numeric
 * "size" strictly greater than 0. Anything less is skipped with a
 * logged reason (per-entry — one bad entry never rejects the others).
 * The setup portal is frozen factory-recovery firmware: it must never
 * install an image it cannot verify, so integrity fields are mandatory,
 * not best-effort. Entries beyond LAMP_FW_MANIFEST_MAX_ENTRIES are
 * ignored. Pure function — host-tested in firmware/tests/host/.
 *
 * @param json      NUL-terminated JSON document
 * @param[out] manifest Populated with available firmwares (zeroed first)
 * @return ESP_OK on success, ESP_ERR_INVALID_RESPONSE on parse failure
 *         or missing/non-array "firmwares", ESP_ERR_INVALID_ARG on NULL
 */
esp_err_t lamp_fw_manifest_parse(const char *json, lamp_fw_manifest_t *manifest);

/**
 * Why the most recent parse (either dialect) rejected its input, as a
 * short customer-readable phrase ("manifest JSON unparseable", "manifest
 * missing sha256"), or NULL when the last parse succeeded or no parse has
 * run since the last fetch began (BUG-343). Both parsers return the one
 * code ESP_ERR_INVALID_RESPONSE for every schema problem; this is how a
 * caller tells them apart on a surface a beta tester can send back.
 * Static string, valid until the next parse or fetch on this task.
 */
const char *lamp_fw_manifest_last_error(void);

/**
 * Fetch and parse the firmware manifest from a URL.
 *
 * @param manifest_url     HTTPS URL to manifest.json
 * @param firmware_name    Value for the X-Firmware identity header
 *                         (e.g. "setup-portal"); mandatory (D5.4)
 * @param firmware_version Value for the X-Version identity header (the
 *                         caller's FIRMWARE_VERSION); mandatory (D5.4)
 * @param[out] manifest    Populated with available firmwares
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG on any NULL argument,
 *         error on HTTP/parse failure
 */
esp_err_t lamp_fw_manifest_fetch(const char *manifest_url,
                                 const char *firmware_name,
                                 const char *firmware_version,
                                 lamp_fw_manifest_t *manifest);

/* =========================================================================
 * Runtime (per-firmware) manifest — schema D2.3 (BUG-11)
 *
 * The runtime update channel (ota-architecture.md §3.2) serves a SINGLE
 * JSON object per firmware — {name, version, url, sha256, size, summary,
 * released_at} — at e.g. https://ota.alurix.io/custom-wifi/manifest.json.
 * This is a different dialect from the aggregate portal contract above
 * (which is frozen and must not change); both share the same fetch
 * mechanics and identity headers (D5.4).
 * ========================================================================= */

/** Parsed runtime manifest (single firmware, schema D2.3). */
typedef struct {
    char name[32];          /**< e.g., "custom-wifi" */
    char version[32];       /**< bare semver, e.g. "1.3.0" (D1.2) */
    char url[256];          /**< HTTPS download URL */
    char sha256[65];        /**< SHA-256 hex string (64 chars) */
    size_t size;            /**< binary size in bytes */
    char summary[160];      /**< one-line release summary (may be empty) */
    char released_at[33];   /**< ISO-8601 timestamp (may be empty) */
    int64_t server_time;    /**< Epoch seconds parsed from the HTTP Date
                             *   response header (fetch only; 0 when absent
                             *   or unparseable). Lets a clockless device
                             *   anchor its once-per-day check cap without
                             *   any extra network connection. */
} lamp_fw_runtime_manifest_t;

/**
 * Parse a runtime manifest JSON document (schema D2.3).
 *
 * Unknown fields are ignored (additions are non-breaking). A non-empty
 * name, version, url, a 64-char sha256 and a positive size are REQUIRED —
 * a manifest missing any of them cannot drive a verified install of the
 * right firmware (§6: SHA-256 verification is mandatory on this channel,
 * and callers match name against their own) and is rejected whole. Pure
 * function — host-tested in firmware/tests/host/.
 *
 * @param json  NUL-terminated JSON document
 * @param[out] out  Populated on success (zeroed first; server_time is
 *                  left 0 — it comes from the fetch, not the body)
 * @return ESP_OK, ESP_ERR_INVALID_RESPONSE on parse/schema failure,
 *         ESP_ERR_INVALID_ARG on NULL
 */
esp_err_t lamp_fw_manifest_parse_runtime(const char *json,
                                         lamp_fw_runtime_manifest_t *out);

/**
 * Fetch and parse a runtime manifest from a URL.
 *
 * Same fetch mechanics as lamp_fw_manifest_fetch: TLS via the embedded
 * certificate bundle, mandatory identity headers (D5.4) —
 * X-Device-ID / X-Version / X-Firmware — and the 4 KB size cap. Also
 * captures the HTTP Date response header into out->server_time.
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG on any NULL argument,
 *         error on HTTP/parse failure
 */
esp_err_t lamp_fw_manifest_fetch_runtime(const char *manifest_url,
                                         const char *firmware_name,
                                         const char *firmware_version,
                                         lamp_fw_runtime_manifest_t *out);

/**
 * Parse an RFC 7231 IMF-fixdate ("Tue, 25 Aug 2026 17:00:00 GMT") into
 * Unix epoch seconds. Pure function — host-tested.
 *
 * @return epoch seconds, or -1 on parse failure
 */
int64_t lamp_http_date_to_epoch(const char *imf_fixdate);

/**
 * Find a firmware entry by name in the manifest.
 *
 * @param manifest  Parsed manifest
 * @param fw_name   Firmware name to look for
 * @return Pointer to entry, or NULL if not found
 */
const lamp_fw_manifest_entry_t *lamp_fw_manifest_find(const lamp_fw_manifest_t *manifest,
                                                      const char *fw_name);

#ifdef __cplusplus
}
#endif
