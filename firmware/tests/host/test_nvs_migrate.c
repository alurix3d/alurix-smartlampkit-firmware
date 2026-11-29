// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — NVS Schema Migration Unit Tests (BUG-141)
 *
 * Spec: docs/ota-architecture.md §7 (D10.1–D10.4). These tests pin the
 * chain runner's contract:
 *   - fresh device (no schema_ver key) migrates v0 → NVS_SCHEMA_VERSION
 *   - a device already at the current version is an idempotent no-op
 *   - a stored schema_ver HIGHER than the firmware's is NOT an error:
 *     proceed normally, write nothing, no down-migration, no wipe (D10.2)
 *   - skip-version sequencing runs every pending step in order, stamping
 *     schema_ver after each completed step, so an interrupted migration
 *     resumes exactly where it stopped (D10.4)
 *   - the v2 -> v3 step (BUG-246) decodes the pre-v3 power-on byte with
 *     the decoder of whichever firmware wrote it and writes the canonical
 *     NVS_KEY_BOOT_POWER once, never overwriting an existing value
 *
 * The real module is compiled as its own translation unit
 * (firmware/shared/src/lamp_nvs_migrate.c, with lamp_boot_power.c for the
 * decoders); this file provides an in-memory NVS mock (HOST_NVS_FULL_MOCK
 * routes the nvs.h API here — u8 and string entries) and a recording
 * event_log_write() (HOST_EVENT_LOG_EXTERN).
 */

#include "unity.h"
#include "esp_err.h"
#include "nvs.h"                /* mock — HOST_NVS_FULL_MOCK gives extern decls */
#include "lamp_nvs.h"
#include "lamp_nvs_migrate.h"
#include "lamp_boot_power.h"

#include <stdint.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* =====================================================================
 * In-memory NVS mock (u8 + string stores, namespace-aware)
 * ===================================================================== */

#define MOCK_MAX_ENTRIES 16
#define MOCK_STR_MAX     32

typedef struct {
    char    ns[16];
    char    key[16];
    uint8_t val;
    bool    used;
} mock_entry_t;

typedef struct {
    char ns[16];
    char key[16];
    char val[MOCK_STR_MAX];
    bool used;
} mock_str_entry_t;

static mock_entry_t     s_store[MOCK_MAX_ENTRIES];
static mock_str_entry_t s_str_store[MOCK_MAX_ENTRIES];
static char s_open_ns[16];          /* namespace of the most recently opened handle */
static int  s_open_count;
static int  s_close_count;
static int  s_set_count;
static int  s_commit_count;

static void mock_nvs_reset(void)
{
    memset(s_store, 0, sizeof(s_store));
    memset(s_str_store, 0, sizeof(s_str_store));
    s_open_ns[0] = '\0';
    s_open_count = s_close_count = s_set_count = s_commit_count = 0;
}

static mock_entry_t *mock_find(const char *ns, const char *key)
{
    for (int i = 0; i < MOCK_MAX_ENTRIES; i++) {
        if (s_store[i].used &&
            strcmp(s_store[i].ns, ns) == 0 &&
            strcmp(s_store[i].key, key) == 0) {
            return &s_store[i];
        }
    }
    return NULL;
}

/* Test helper: seed / read the store directly */
static void mock_seed_u8(const char *ns, const char *key, uint8_t val)
{
    mock_entry_t *e = mock_find(ns, key);
    if (!e) {
        for (int i = 0; i < MOCK_MAX_ENTRIES; i++) {
            if (!s_store[i].used) { e = &s_store[i]; break; }
        }
        TEST_ASSERT_NOT_NULL_MESSAGE(e, "mock NVS store full");
        snprintf(e->ns, sizeof(e->ns), "%s", ns);
        snprintf(e->key, sizeof(e->key), "%s", key);
        e->used = true;
    }
    e->val = val;
}

/* Returns -1 when absent, else the stored u8. */
static int mock_read_u8(const char *ns, const char *key)
{
    mock_entry_t *e = mock_find(ns, key);
    return e ? (int)e->val : -1;
}

static mock_str_entry_t *mock_find_str(const char *ns, const char *key)
{
    for (int i = 0; i < MOCK_MAX_ENTRIES; i++) {
        if (s_str_store[i].used &&
            strcmp(s_str_store[i].ns, ns) == 0 &&
            strcmp(s_str_store[i].key, key) == 0) {
            return &s_str_store[i];
        }
    }
    return NULL;
}

static void mock_seed_str(const char *ns, const char *key, const char *val)
{
    mock_str_entry_t *e = mock_find_str(ns, key);
    if (!e) {
        for (int i = 0; i < MOCK_MAX_ENTRIES; i++) {
            if (!s_str_store[i].used) { e = &s_str_store[i]; break; }
        }
        TEST_ASSERT_NOT_NULL_MESSAGE(e, "mock NVS string store full");
        snprintf(e->ns, sizeof(e->ns), "%s", ns);
        snprintf(e->key, sizeof(e->key), "%s", key);
        e->used = true;
    }
    snprintf(e->val, sizeof(e->val), "%s", val);
}

/* ---- nvs.h API surface used by lamp_nvs_migrate.c ---- */

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)mode;
    snprintf(s_open_ns, sizeof(s_open_ns), "%s", ns);
    s_open_count++;
    *h = 1;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    (void)h;
    s_close_count++;
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v)
{
    (void)h;
    mock_entry_t *e = mock_find(s_open_ns, k);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    *v = e->val;
    return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v)
{
    (void)h;
    s_set_count++;
    mock_seed_u8(s_open_ns, k, v);
    return ESP_OK;
}

esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *l)
{
    (void)h;
    mock_str_entry_t *e = mock_find_str(s_open_ns, k);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    size_t need = strlen(e->val) + 1;
    if (v == NULL) { *l = need; return ESP_OK; }
    if (*l < need) return ESP_FAIL;      /* stands in for ESP_ERR_NVS_INVALID_LENGTH */
    memcpy(v, e->val, need);
    *l = need;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v)
{
    (void)h;
    s_set_count++;
    mock_seed_str(s_open_ns, k, v);
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    s_commit_count++;
    return ESP_OK;
}

/* =====================================================================
 * Recording event_log_write mock
 * ===================================================================== */

#define MOCK_MAX_LOGS 8

static int  s_log_count;
static char s_last_log_tag[16];
static char s_last_log_msg[160];
static char s_log_msgs[MOCK_MAX_LOGS][160];

void event_log_write(const char *tag, const char *format, ...)
{
    snprintf(s_last_log_tag, sizeof(s_last_log_tag), "%s", tag);
    va_list args;
    va_start(args, format);
    vsnprintf(s_last_log_msg, sizeof(s_last_log_msg), format, args);
    va_end(args);
    if (s_log_count < MOCK_MAX_LOGS) {
        snprintf(s_log_msgs[s_log_count], sizeof(s_log_msgs[0]), "%s", s_last_log_msg);
    }
    s_log_count++;
}

/* True if any recorded log line contains `needle`. */
static bool mock_log_contains(const char *needle)
{
    int n = s_log_count < MOCK_MAX_LOGS ? s_log_count : MOCK_MAX_LOGS;
    for (int i = 0; i < n; i++) {
        if (strstr(s_log_msgs[i], needle) != NULL) return true;
    }
    return false;
}

/* =====================================================================
 * Fake migration steps (for the injectable-chain tests)
 * ===================================================================== */

#define FAKE_KEY_A "fake_a"     /* written by step A — additive new key */
#define FAKE_KEY_B "fake_b"     /* written by step B — additive new key */

static int s_step_order[8];
static int s_steps_run;
static bool s_step_b_should_fail;

static esp_err_t fake_step_v0_to_v1(void)
{
    s_step_order[s_steps_run++] = 1;
    /* D10.4: a step tolerates key-not-found — read a key that may be
     * absent, default it, and write additively. */
    uint8_t existing = 0;
    if (mock_read_u8(NVS_NS_DEVICE_CONFIG, FAKE_KEY_A) >= 0) {
        existing = (uint8_t)mock_read_u8(NVS_NS_DEVICE_CONFIG, FAKE_KEY_A);
    }
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, FAKE_KEY_A, (uint8_t)(existing | 0x01));
    return ESP_OK;
}

static esp_err_t fake_step_v1_to_v2(void)
{
    s_step_order[s_steps_run++] = 2;
    if (s_step_b_should_fail) return ESP_FAIL;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, FAKE_KEY_B, 0xB2);
    return ESP_OK;
}

static const lamp_nvs_migrate_step_t s_fake_chain[] = {
    fake_step_v0_to_v1,
    fake_step_v1_to_v2,
};

/* BUG-274: a chain with a NULL hole at index 1 (no v1→v2 step). */
static const lamp_nvs_migrate_step_t s_gap_chain[] = {
    fake_step_v0_to_v1,
    NULL,
};

/* =====================================================================
 * Unity fixtures
 * ===================================================================== */

void setUp(void)
{
    mock_nvs_reset();
    s_log_count = 0;
    s_last_log_tag[0] = '\0';
    s_last_log_msg[0] = '\0';
    memset(s_log_msgs, 0, sizeof(s_log_msgs));
    s_steps_run = 0;
    memset(s_step_order, 0, sizeof(s_step_order));
    s_step_b_should_fail = false;
}

void tearDown(void)
{
    /* Every open handle must be closed on every path. */
    TEST_ASSERT_EQUAL_MESSAGE(s_open_count, s_close_count,
                              "nvs handle leaked (open != close)");
}

/* =====================================================================
 * Tests — the real chain (lamp_nvs_migrate)
 * ===================================================================== */

void test_fresh_device_migrates_to_current(void)
{
    /* §7: key-not-found ⇒ v0 (pre-schema device) ⇒ ends at
     * NVS_SCHEMA_VERSION with the version stamped. */
    TEST_ASSERT_EQUAL(-1, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(NVS_SCHEMA_VERSION,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_GREATER_OR_EQUAL(1, s_commit_count);
}

void test_already_current_is_idempotent_noop(void)
{
    /* Running at the current version writes nothing. */
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER, NVS_SCHEMA_VERSION);

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(NVS_SCHEMA_VERSION,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_EQUAL_MESSAGE(0, s_set_count, "no-op run must not write NVS");
}

void test_repeated_run_is_idempotent(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());
    int writes_after_first = s_set_count;

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(NVS_SCHEMA_VERSION,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_EQUAL_MESSAGE(writes_after_first, s_set_count,
                              "second run must not write NVS again");
}

void test_higher_stored_schema_is_not_an_error(void)
{
    /* D10.2: rollback case — newer firmware wrote NVS. Proceed normally,
     * no down-migration, no wipe; one INFO line via event_log_write. */
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER, 5);

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL_MESSAGE(5,
        mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER),
        "stored schema_ver must be left untouched");
    TEST_ASSERT_EQUAL_MESSAGE(0, s_set_count, "no down-migration writes");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_log_count, "exactly one INFO line");
    TEST_ASSERT_EQUAL_STRING("nvs", s_last_log_tag);
}

void test_v1_device_migrates_to_current_via_real_chain(void)
{
    /* A beta device stamped v1 must walk the whole built-in chain: the
     * v1->v2 step (BUG-11) is additive and a no-op beyond the stamp, and
     * the v2->v3 step (BUG-246) has nothing to migrate on a device that
     * never set a power-on behavior — so the only visible effect is the
     * stamp landing at NVS_SCHEMA_VERSION. */
    TEST_ASSERT_EQUAL(3, NVS_SCHEMA_VERSION);   /* keep in step with lamp_nvs.h */
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER, 1);

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(3, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_EQUAL_MESSAGE(-1,
        mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER),
        "no pre-v3 power-on byte => no boot_pwr written (reader defaults to restore)");
}

/* =====================================================================
 * Tests — v2 -> v3 (BUG-246): the power-on encoding unification
 *
 * Pre-v3, custom-wifi stored 0/1/2 (restore/off/on) under
 * NVS_KEY_POWER_ON_MODE and zigbee stored the raw ZCL StartUpOnOff byte
 * (0x00 off, 0x01 on, 0x02 toggle, 0xFF restore) under the SAME key. The
 * step must decode the byte with the decoder of the firmware that wrote
 * it — the portal's NVS_KEY_PROTOCOL says which — and write the
 * lamp_boot_power_t value under NVS_KEY_BOOT_POWER. The old key is never
 * touched (additive rule).
 * ===================================================================== */

static void seed_v2_device(int pwr_on, const char *protocol)
{
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER, 2);
    if (pwr_on >= 0) {
        mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_POWER_ON_MODE, (uint8_t)pwr_on);
    }
    if (protocol != NULL) {
        mock_seed_str(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROTOCOL, protocol);
    }
}

void test_v2_to_v3_custom_wifi_byte_uses_the_0_1_2_decoder(void)
{
    /* (a) custom-wifi wrote 1 = "always off". */
    seed_v2_device(1, "custom-wifi");

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(3, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_EQUAL(LAMP_BOOT_POWER_OFF,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));
    TEST_ASSERT_EQUAL_MESSAGE(1,
        mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_POWER_ON_MODE),
        "the deprecated key is left exactly as it was (additive rule)");
    TEST_ASSERT_TRUE_MESSAGE(
        mock_log_contains("Migrated power-on setting to schema v3 (always off)"),
        "the step logs what it decided, by name");
    TEST_ASSERT_TRUE_MESSAGE(mock_log_contains("Schema migrated v2 -> v3"),
                             "the runner still logs the overall migration");
}

void test_v2_to_v3_zigbee_byte_uses_the_zcl_decoder(void)
{
    /* (b) the same byte, 1, written by zigbee is ZCL 0x01 = "always ON".
     * This is the BUG-246 defect: pre-v3 custom-wifi read it as "off". */
    seed_v2_device(0x01, "zigbee");

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(LAMP_BOOT_POWER_ON,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));
    TEST_ASSERT_EQUAL(3, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_EQUAL(0x01, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_POWER_ON_MODE));
    TEST_ASSERT_TRUE(mock_log_contains("(always on)"));
}

void test_v2_to_v3_zigbee_restore_byte_becomes_restore(void)
{
    /* (c) ZCL 0xFF = restore previous — the byte BUG-294 found leaking into
     * /api/config as 255. Canonical restore is 0. */
    seed_v2_device(0xFF, "zigbee");

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(LAMP_BOOT_POWER_RESTORE,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));
    TEST_ASSERT_EQUAL(0xFF, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_POWER_ON_MODE));
}

void test_v2_to_v3_zigbee_toggle_survives(void)
{
    /* ZCL 0x02 = toggle has no custom-wifi spelling but IS a canonical
     * value (3) — a zigbee user's toggle setting must not degrade. */
    seed_v2_device(0x02, "zigbee");

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(LAMP_BOOT_POWER_TOGGLE,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));
}

void test_v2_to_v3_no_protocol_key_uses_the_custom_wifi_decoder(void)
{
    /* (d) a device that never went through the portal (bench seed) has no
     * protocol key; the byte is treated as custom-wifi's 0/1/2 — 2 = on. */
    seed_v2_device(2, NULL);

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(LAMP_BOOT_POWER_ON,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));
    TEST_ASSERT_EQUAL(3, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
}

void test_v2_to_v3_esphome_protocol_uses_the_custom_wifi_decoder(void)
{
    /* ESPHome never writes the key, so a stray byte on an esphome device
     * can only have come from custom-wifi — "not zigbee" is the rule. */
    seed_v2_device(1, "esphome");

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(LAMP_BOOT_POWER_OFF,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));
}

void test_v2_to_v3_nothing_to_migrate_when_old_key_absent(void)
{
    /* (e) no pwr_on => no boot_pwr written, no power-on log line, but the
     * schema is still stamped 3 so the step never re-runs. */
    seed_v2_device(-1, "custom-wifi");

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(3, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_EQUAL(-1, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));
    TEST_ASSERT_FALSE(mock_log_contains("Migrated power-on setting"));
    /* Exactly one NVS write: the schema stamp. */
    TEST_ASSERT_EQUAL(1, s_set_count);
}

void test_v2_to_v3_existing_boot_pwr_is_never_overwritten(void)
{
    /* (f) idempotence: boot_pwr already holds a canonical value (a v3
     * firmware wrote it, or this step committed it and then crashed before
     * the runner's stamp). The step must keep it even though the old byte
     * would decode differently. */
    seed_v2_device(1, "custom-wifi");   /* old byte says "off"... */
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER, LAMP_BOOT_POWER_TOGGLE);

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL_MESSAGE(LAMP_BOOT_POWER_TOGGLE,
        mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER),
        "an existing boot_pwr must not be overwritten by the old byte");
    TEST_ASSERT_EQUAL(3, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_FALSE(mock_log_contains("Migrated power-on setting"));
}

void test_v2_to_v3_rerun_does_not_rewrite(void)
{
    /* Running the chain twice must not touch boot_pwr again — and a
     * user who changed the setting between runs keeps the new value. */
    seed_v2_device(1, "custom-wifi");
    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());
    TEST_ASSERT_EQUAL(LAMP_BOOT_POWER_OFF,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));

    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER, LAMP_BOOT_POWER_ON);
    int writes = s_set_count;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());
    TEST_ASSERT_EQUAL(writes, s_set_count);
    TEST_ASSERT_EQUAL(LAMP_BOOT_POWER_ON,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));
}

void test_fresh_device_with_legacy_byte_walks_the_whole_chain(void)
{
    /* (g) a pre-schema (v0) device that already holds a custom-wifi byte
     * runs v0->v1->v2->v3 and ends with the canonical value. */
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_POWER_ON_MODE, 2);
    mock_seed_str(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROTOCOL, "custom-wifi");

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate());

    TEST_ASSERT_EQUAL(3, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_EQUAL(LAMP_BOOT_POWER_ON,
                      mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_POWER));
}

/* =====================================================================
 * Tests — skip-version sequencing (injected fake chain, target v2)
 * ===================================================================== */

void test_skip_version_chain_runs_steps_in_order(void)
{
    /* Fresh (v0) device with a simulated future target of v2: both steps
     * must run, in order, and schema_ver must land at 2. */
    esp_err_t err = lamp_nvs_migrate_run(2, s_fake_chain, 2);

    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL(2, s_steps_run);
    TEST_ASSERT_EQUAL(1, s_step_order[0]);
    TEST_ASSERT_EQUAL(2, s_step_order[1]);
    TEST_ASSERT_EQUAL(2, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    /* Additive: both steps' new keys exist */
    TEST_ASSERT_EQUAL(0x01, mock_read_u8(NVS_NS_DEVICE_CONFIG, FAKE_KEY_A));
    TEST_ASSERT_EQUAL(0xB2, mock_read_u8(NVS_NS_DEVICE_CONFIG, FAKE_KEY_B));
}

void test_skip_version_chain_rerun_is_idempotent(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate_run(2, s_fake_chain, 2));
    TEST_ASSERT_EQUAL(2, s_steps_run);

    /* Second run: already at v2 — no steps, no writes. */
    int writes = s_set_count;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate_run(2, s_fake_chain, 2));
    TEST_ASSERT_EQUAL_MESSAGE(2, s_steps_run, "no step may run twice");
    TEST_ASSERT_EQUAL(writes, s_set_count);
    TEST_ASSERT_EQUAL(2, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
}

void test_partial_migration_resumes_from_last_stamp(void)
{
    /* D10.4: schema_ver is stamped after each completed step, so a failed
     * step leaves the chain resumable — the re-run starts at the failed
     * step, not from scratch. */
    s_step_b_should_fail = true;
    TEST_ASSERT_EQUAL(ESP_FAIL, lamp_nvs_migrate_run(2, s_fake_chain, 2));
    TEST_ASSERT_EQUAL_MESSAGE(1,
        mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER),
        "completed step v0->v1 must stay stamped after v1->v2 fails");

    s_step_b_should_fail = false;
    s_steps_run = 0;
    memset(s_step_order, 0, sizeof(s_step_order));

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate_run(2, s_fake_chain, 2));
    TEST_ASSERT_EQUAL_MESSAGE(1, s_steps_run, "only the failed step re-runs");
    TEST_ASSERT_EQUAL(2, s_step_order[0]);
    TEST_ASSERT_EQUAL(2, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
}

void test_v1_device_with_v2_target_runs_only_pending_step(void)
{
    /* Device already at v1 sees only the v1->v2 step. */
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER, 1);

    TEST_ASSERT_EQUAL(ESP_OK, lamp_nvs_migrate_run(2, s_fake_chain, 2));

    TEST_ASSERT_EQUAL(1, s_steps_run);
    TEST_ASSERT_EQUAL(2, s_step_order[0]);
    TEST_ASSERT_EQUAL(2, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
    TEST_ASSERT_EQUAL_MESSAGE(-1,
        mock_read_u8(NVS_NS_DEVICE_CONFIG, FAKE_KEY_A),
        "skipped step must not have run");
}

void test_null_intermediate_step_errors_without_stamping(void)
{
    /* BUG-274: a NULL hole in the chain is a registration error. The
     * runner must stop with an error and must NOT stamp the schema
     * version past the last step that actually executed. */
    esp_err_t err = lamp_nvs_migrate_run(2, s_gap_chain, 2);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, err);
    TEST_ASSERT_EQUAL_MESSAGE(1, s_steps_run,
                              "only the real v0->v1 step may run");
    TEST_ASSERT_EQUAL_MESSAGE(1,
        mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER),
        "stamp must stay at the last EXECUTED step, never past the gap");
}

void test_target_beyond_registered_steps_errors_without_stamp(void)
{
    /* BUG-274: target version beyond the registered steps (v >= n_steps)
     * is an error — never a silent stamp of an unexecuted migration. */
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER, 2);

    esp_err_t err = lamp_nvs_migrate_run(3, s_fake_chain, 2);

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, err);
    TEST_ASSERT_EQUAL_MESSAGE(0, s_steps_run, "no step exists to run");
    TEST_ASSERT_EQUAL_MESSAGE(0, s_set_count,
                              "schema stamp must not be written");
    TEST_ASSERT_EQUAL(2, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_SCHEMA_VER));
}

/* =====================================================================
 * Runner
 * ===================================================================== */

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_fresh_device_migrates_to_current);
    RUN_TEST(test_already_current_is_idempotent_noop);
    RUN_TEST(test_repeated_run_is_idempotent);
    RUN_TEST(test_higher_stored_schema_is_not_an_error);
    RUN_TEST(test_v1_device_migrates_to_current_via_real_chain);

    RUN_TEST(test_v2_to_v3_custom_wifi_byte_uses_the_0_1_2_decoder);
    RUN_TEST(test_v2_to_v3_zigbee_byte_uses_the_zcl_decoder);
    RUN_TEST(test_v2_to_v3_zigbee_restore_byte_becomes_restore);
    RUN_TEST(test_v2_to_v3_zigbee_toggle_survives);
    RUN_TEST(test_v2_to_v3_no_protocol_key_uses_the_custom_wifi_decoder);
    RUN_TEST(test_v2_to_v3_esphome_protocol_uses_the_custom_wifi_decoder);
    RUN_TEST(test_v2_to_v3_nothing_to_migrate_when_old_key_absent);
    RUN_TEST(test_v2_to_v3_existing_boot_pwr_is_never_overwritten);
    RUN_TEST(test_v2_to_v3_rerun_does_not_rewrite);
    RUN_TEST(test_fresh_device_with_legacy_byte_walks_the_whole_chain);

    RUN_TEST(test_skip_version_chain_runs_steps_in_order);
    RUN_TEST(test_skip_version_chain_rerun_is_idempotent);
    RUN_TEST(test_partial_migration_resumes_from_last_stamp);
    RUN_TEST(test_v1_device_with_v2_target_runs_only_pending_step);

    RUN_TEST(test_null_intermediate_step_errors_without_stamping);
    RUN_TEST(test_target_beyond_registered_steps_errors_without_stamp);

    return UNITY_END();
}
