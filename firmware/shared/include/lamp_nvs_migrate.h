// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — NVS Schema Migration (BUG-141)
 *
 * Forward-only, idempotent NVS schema migration chain shared by all
 * firmwares. Spec: docs/ota-architecture.md §7 (D10.1–D10.4).
 *
 * Call lamp_nvs_migrate() once per boot, immediately after nvs_flash_init()
 * succeeds and BEFORE anything else reads NVS.
 *
 * Rules (D10.2 / D10.4):
 *  - Steps are forward-only and idempotent; every step tolerates
 *    ESP_ERR_NVS_NOT_FOUND (a device may skip versions, e.g. v1 → v5).
 *  - Migrations are ADDITIVE: existing keys never change type or meaning.
 *  - A stored schema version HIGHER than NVS_SCHEMA_VERSION is NOT an
 *    error: newer firmware wrote NVS, older firmware proceeds normally —
 *    no down-migration, no wipe.
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * One migration step. Step at index N migrates schema vN → v(N+1).
 * Must be idempotent and tolerate any expected key being absent.
 */
typedef esp_err_t (*lamp_nvs_migrate_step_t)(void);

/**
 * Run the NVS schema migration chain up to NVS_SCHEMA_VERSION.
 *
 * Reads NVS_KEY_SCHEMA_VER from NVS_NS_DEVICE_CONFIG (key-not-found ⇒ 0,
 * a pre-schema device), runs each pending step in order, and stamps the
 * new schema version after each completed step so an interrupted
 * migration resumes where it stopped.
 *
 * @return ESP_OK on success (including nothing-to-do and the
 *         stored-version-higher case); the failing step's / NVS error
 *         otherwise. Already-completed steps stay stamped on failure.
 */
esp_err_t lamp_nvs_migrate(void);

/**
 * Core chain runner — the host-test seam.
 *
 * lamp_nvs_migrate() calls this with the built-in step table and
 * NVS_SCHEMA_VERSION; tests inject a fake table / target version to
 * exercise skip-version sequencing without waiting for a real v2.
 *
 * @param target_version schema version to migrate up to
 * @param steps          steps[N] migrates vN → v(N+1). A NULL entry, or a
 *                       target beyond n_steps, is a registration error
 *                       (BUG-274): the runner stops with
 *                       ESP_ERR_INVALID_STATE and never stamps a version
 *                       whose step did not execute — completed steps stay
 *                       stamped.
 * @param n_steps        number of entries in steps
 */
esp_err_t lamp_nvs_migrate_run(uint8_t target_version,
                               const lamp_nvs_migrate_step_t *steps,
                               size_t n_steps);

#ifdef __cplusplus
}
#endif
