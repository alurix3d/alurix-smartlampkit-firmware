// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — NVS Schema Migration (BUG-141)
 *
 * Implements the forward-only migration chain from docs/ota-architecture.md
 * §7 (D10.1–D10.4). See lamp_nvs_migrate.h for the contract.
 *
 * Adding a step (the AGENTS.md §6 NVS change rule):
 *   1. Increment NVS_SCHEMA_VERSION in lamp_nvs.h.
 *   2. Add a migrate_vN_to_vN1() below and append it to s_steps.
 *      The step must be additive (existing keys never change type or
 *      meaning), idempotent, and tolerant of ESP_ERR_NVS_NOT_FOUND.
 *   3. Make sure the host migration test suite passes
 *      (firmware/tests/host/test_nvs_migrate.c).
 */

#include "lamp_nvs_migrate.h"
#include "lamp_nvs.h"
#include "lamp_boot_power.h"
#include "event_log.h"

#include "nvs.h"
#include "esp_log.h"

#include <string.h>

static const char *TAG = "nvs_migrate";

/* =========================================================================
 * Migration steps — s_steps[N] migrates schema vN → v(N+1)
 * ========================================================================= */

/**
 * v0 → v1.
 *
 * Schema v1 is DEFINED as the key set at the moment the first beta board
 * ships — i.e. today's keys (ota-architecture.md §7: "No devices shipped
 * yet — schema v1 is defined as the key set at the moment the first beta
 * board ships. No legacy migration needed."). A v0 device therefore
 * already holds v1-shaped data, and this step is a no-op beyond the
 * schema_ver stamp the runner writes. It exists so the chain structure is
 * in place for the first real step (v1 → v2).
 */
static esp_err_t migrate_v0_to_v1(void)
{
    return ESP_OK;
}

/**
 * v1 → v2 (BUG-11, Phase 4).
 *
 * Adds the custom-wifi update-client keys to NVS_NS_DEVICE_CONFIG:
 * NVS_KEY_UPD_LAST_CHECK (i64), NVS_KEY_UPD_DISMISSED (str), and — folded
 * into this same step during Phase 4 review, which is legal because v2
 * had not shipped anywhere (develop only, no stamped devices) —
 * NVS_KEY_UPD_SEEN_VER / NVS_KEY_UPD_SEEN_SUM (str). All four are new and
 * every reader tolerates ESP_ERR_NVS_NOT_FOUND ("never checked" /
 * "nothing dismissed" / "nothing seen" are the natural defaults), so per
 * the additive rule (D10.2) there is nothing to transform — the step is a
 * no-op beyond the schema_ver stamp the runner writes. It exists so the
 * first real schema change exercises the chain honestly rather than
 * skipping it.
 */
static esp_err_t migrate_v1_to_v2(void)
{
    return ESP_OK;
}

/**
 * v2 → v3 (BUG-246).
 *
 * Adds NVS_KEY_BOOT_POWER, the one power-on-behavior encoding every
 * firmware reads and writes (the lamp_boot_power_t value itself). Before
 * v3 custom-wifi and zigbee both stored their own value space under
 * NVS_KEY_POWER_ON_MODE — 0/1/2 versus the raw ZCL StartUpOnOff byte — so
 * a device that switched protocol read the other firmware's byte wrongly
 * (ZCL 0x01 "on" is custom-wifi's "off"; custom-wifi's 1 "off" is ZCL
 * "on"). This step decodes the old byte ONCE, choosing the decoder by who
 * last owned the device: NVS_KEY_PROTOCOL "zigbee" means zigbee wrote it,
 * anything else (custom-wifi, or no protocol key at all) means the 0/1/2
 * encoding. The old key is left untouched (additive rule, D10.2) and is
 * never written again; the firmwares' readers default an absent new key
 * to restore, so a device that never set a power-on behavior needs no
 * write at all.
 *
 * What the hint cannot cover: NVS_KEY_PROTOCOL names the CURRENT protocol,
 * not the author of the byte. The chain runs in the setup portal too, and
 * a v3 portal migrates before the user picks a new protocol, so a switch
 * made through it is decoded correctly. A device that goes from a pre-v3
 * zigbee image to a v3 custom-wifi image (or the reverse) through a PRE-v3
 * portal — the factory partition is never updated over the air — reaches
 * this step with the new protocol already written, and the byte is decoded
 * with the wrong decoder. That is the pre-v3 behaviour, not a new fault,
 * and it is corrected the first time the user sets the power-on behavior.
 *
 * Steps take no handle (lamp_nvs_migrate_step_t is esp_err_t fn(void)),
 * so this one opens NVS_NS_DEVICE_CONFIG itself — a second handle on the
 * namespace the runner already holds, which NVS allows — and closes it on
 * every path. Idempotent: an existing NVS_KEY_BOOT_POWER is never
 * overwritten, so a crash after this step's commit but before the runner's
 * stamp re-runs it as a no-op.
 */
static esp_err_t migrate_v2_to_v3(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "v2->v3: cannot open %s: 0x%x", NVS_NS_DEVICE_CONFIG, err);
        return err;
    }

    uint8_t existing = 0;
    err = nvs_get_u8(h, NVS_KEY_BOOT_POWER, &existing);
    if (err == ESP_OK) {
        nvs_close(h);           /* already migrated (or written by v3 firmware) */
        return ESP_OK;
    }
    if (err != ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(h);
        return err;
    }

    uint8_t legacy = 0;
    err = nvs_get_u8(h, NVS_KEY_POWER_ON_MODE, &legacy);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_close(h);           /* nothing to migrate: reader defaults to restore */
        return ESP_OK;
    }
    if (err != ESP_OK) {
        nvs_close(h);
        return err;
    }

    /* The portal writes NVS_KEY_PROTOCOL; a device that never went through
     * it (bench seed, factory test) has no key, and that is not an error. */
    char protocol[16] = "";
    size_t len = sizeof(protocol);
    if (nvs_get_str(h, NVS_KEY_PROTOCOL, protocol, &len) != ESP_OK) {
        protocol[0] = '\0';
    }

    lamp_boot_power_t policy = (strcmp(protocol, "zigbee") == 0)
        ? lamp_boot_power_from_zcl_startup(legacy)
        : lamp_boot_power_from_nvs_mode(legacy);

    err = nvs_set_u8(h, NVS_KEY_BOOT_POWER, (uint8_t)policy);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "v2->v3: cannot write %s: 0x%x", NVS_KEY_BOOT_POWER, err);
        return err;
    }

    event_log_write("nvs", "Migrated power-on setting to schema v3 (%s)",
                    lamp_boot_power_name(policy));
    return ESP_OK;
}

static const lamp_nvs_migrate_step_t s_steps[NVS_SCHEMA_VERSION] = {
    migrate_v0_to_v1,           /* v0 → v1 */
    migrate_v1_to_v2,           /* v1 → v2 */
    migrate_v2_to_v3,           /* v2 → v3 (BUG-246) */
};

/* =========================================================================
 * Chain runner
 * ========================================================================= */

esp_err_t lamp_nvs_migrate_run(uint8_t target_version,
                               const lamp_nvs_migrate_step_t *steps,
                               size_t n_steps)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot open %s: 0x%x", NVS_NS_DEVICE_CONFIG, err);
        return err;
    }

    uint8_t stored = 0;
    err = nvs_get_u8(h, NVS_KEY_SCHEMA_VER, &stored);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        stored = 0;             /* pre-schema device */
        err = ESP_OK;
    } else if (err != ESP_OK) {
        nvs_close(h);
        return err;
    }

    if (stored > target_version) {
        /* D10.2: newer firmware wrote NVS and we rolled back. Migrations
         * are additive, so this firmware runs fine against the newer
         * schema — proceed normally. No down-migration, no wipe. */
        event_log_write("nvs", "Schema v%u newer than firmware v%u — "
                        "proceeding (additive schema, no down-migration)",
                        (unsigned)stored, (unsigned)target_version);
        nvs_close(h);
        return ESP_OK;
    }

    if (stored == target_version) {
        nvs_close(h);
        return ESP_OK;          /* nothing to do */
    }

    for (uint8_t v = stored; v < target_version; v++) {
        /* BUG-274: a missing or NULL step is a registration error, never
         * a silent skip — stamping v+1 without executing a step would
         * permanently record a migration that never ran (the chain is
         * forward-only, so the stamp can never be walked back). Stop
         * WITHOUT stamping; already-completed steps stay stamped. */
        if ((size_t)v >= n_steps || steps[v] == NULL) {
            ESP_LOGE(TAG, "No migration step registered for v%u->v%u "
                     "(n_steps=%u) — aborting, schema stays at v%u",
                     (unsigned)v, (unsigned)(v + 1), (unsigned)n_steps,
                     (unsigned)v);
            nvs_close(h);
            return ESP_ERR_INVALID_STATE;
        }
        err = steps[v]();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Migration step v%u->v%u failed: 0x%x",
                     (unsigned)v, (unsigned)(v + 1), err);
            break;
        }
        /* Stamp after each completed step so an interrupted migration
         * resumes exactly where it stopped (steps are idempotent, so a
         * re-run of the last step after a crash-before-stamp is safe). */
        err = nvs_set_u8(h, NVS_KEY_SCHEMA_VER, (uint8_t)(v + 1));
        if (err != ESP_OK) break;
        err = nvs_commit(h);
        if (err != ESP_OK) break;
    }

    if (err == ESP_OK) {
        event_log_write("nvs", "Schema migrated v%u -> v%u",
                        (unsigned)stored, (unsigned)target_version);
    }

    nvs_close(h);
    return err;
}

esp_err_t lamp_nvs_migrate(void)
{
    return lamp_nvs_migrate_run(NVS_SCHEMA_VERSION, s_steps,
                                sizeof(s_steps) / sizeof(s_steps[0]));
}
