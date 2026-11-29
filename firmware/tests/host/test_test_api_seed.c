// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — custom-wifi TEST-API provisioning seed (BUG-301)
 *
 * test_api_seed_provisioning() is what makes a HIL build of custom-wifi
 * self-provisioning: it writes the compiled-in debug credentials and
 * dev_config/provisioned=1, the footprint the setup portal leaves. Compiles
 * the REAL header against an in-memory NVS with namespaces, so the cases
 * that decide main.c's boot branch are pinned on the host:
 *
 *   - erased NVS: credentials seeded, then provisioned=1 (CW-50/CW-53 from a
 *     factory-fresh board);
 *   - credentials present, flag missing: provisioned=1 written, credentials
 *     untouched. This is the portal-residue case (POST /api/wifi/connect
 *     saves credentials and leaves the flag to the download step) that the
 *     old seed skipped, so CW-53 failed on HIL run 40462746622;
 *   - already provisioned: nothing is written;
 *   - no debug SSID compiled in: nothing is written;
 *   - first_conn is never touched.
 */

#include "unity.h"
#include "esp_err.h"
#include "nvs.h"
#include "lamp_nvs.h"
#include "test_api_seed.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* ---- In-memory NVS: (namespace, key) → str or u8 -------------------- */

#define MAX_ENTRIES 16
#define MAX_HANDLES 4

typedef struct {
    char ns[16];
    char key[16];
    bool is_str;
    char str[72];
    uint8_t u8;
    bool committed;
} entry_t;

static entry_t s_entries[MAX_ENTRIES];
static int     s_n_entries;
static char    s_handle_ns[MAX_HANDLES + 1][16];
static int     s_next_handle;
static int     s_writes;
/* Order in which keys became durable, "ns/key" per commit. */
static char    s_commit_log[8][40];
static int     s_n_commits;

static entry_t *find(const char *ns, const char *key)
{
    for (int i = 0; i < s_n_entries; i++) {
        if (strcmp(s_entries[i].ns, ns) == 0 && strcmp(s_entries[i].key, key) == 0) {
            return &s_entries[i];
        }
    }
    return NULL;
}

static entry_t *upsert(const char *ns, const char *key)
{
    entry_t *e = find(ns, key);
    if (!e) {
        TEST_ASSERT_LESS_THAN(MAX_ENTRIES, s_n_entries);
        e = &s_entries[s_n_entries++];
        memset(e, 0, sizeof(*e));
        snprintf(e->ns, sizeof(e->ns), "%s", ns);
        snprintf(e->key, sizeof(e->key), "%s", key);
    }
    e->committed = false;
    s_writes++;
    return e;
}

/* Test setup: a value already durable in flash before the seed runs. */
static void preload_str(const char *ns, const char *key, const char *v)
{
    entry_t *e = upsert(ns, key);
    e->is_str = true;
    snprintf(e->str, sizeof(e->str), "%s", v);
    e->committed = true;
    s_writes--;
}

static void preload_u8(const char *ns, const char *key, uint8_t v)
{
    entry_t *e = upsert(ns, key);
    e->is_str = false;
    e->u8 = v;
    e->committed = true;
    s_writes--;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)mode;
    TEST_ASSERT_LESS_OR_EQUAL(MAX_HANDLES, s_next_handle);
    nvs_handle_t id = (nvs_handle_t)(++s_next_handle);
    snprintf(s_handle_ns[id], sizeof(s_handle_ns[id]), "%s", ns);
    *h = id;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h) { (void)h; }

esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *l)
{
    entry_t *e = find(s_handle_ns[h], k);
    if (!e || !e->is_str) return ESP_ERR_NVS_NOT_FOUND;
    size_t need = strlen(e->str) + 1;
    if (v) {
        if (*l < need) return ESP_FAIL;
        memcpy(v, e->str, need);
    }
    *l = need;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v)
{
    entry_t *e = upsert(s_handle_ns[h], k);
    e->is_str = true;
    snprintf(e->str, sizeof(e->str), "%s", v);
    return ESP_OK;
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v)
{
    entry_t *e = find(s_handle_ns[h], k);
    if (!e || e->is_str) return ESP_ERR_NVS_NOT_FOUND;
    *v = e->u8;
    return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v)
{
    entry_t *e = upsert(s_handle_ns[h], k);
    e->is_str = false;
    e->u8 = v;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    for (int i = 0; i < s_n_entries; i++) {
        entry_t *e = &s_entries[i];
        if (!e->committed && strcmp(e->ns, s_handle_ns[h]) == 0) {
            e->committed = true;
            TEST_ASSERT_LESS_THAN(8, s_n_commits);
            snprintf(s_commit_log[s_n_commits++], sizeof(s_commit_log[0]),
                     "%s/%s", e->ns, e->key);
        }
    }
    return ESP_OK;
}

/* Declared by the mock headers; the header under test does not use them. */
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k) { (void)h; (void)k; return ESP_OK; }
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *l)
{ (void)h; (void)k; (void)v; (void)l; return ESP_ERR_NVS_NOT_FOUND; }
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t l)
{ (void)h; (void)k; (void)v; (void)l; return ESP_OK; }

void setUp(void)
{
    memset(s_entries, 0, sizeof(s_entries));
    memset(s_handle_ns, 0, sizeof(s_handle_ns));
    memset(s_commit_log, 0, sizeof(s_commit_log));
    s_n_entries = s_next_handle = s_writes = s_n_commits = 0;
}
void tearDown(void) {}

/* A committed u8 at ns/key, or -1 when absent or not yet committed. */
static int durable_u8(const char *ns, const char *key)
{
    entry_t *e = find(ns, key);
    if (!e || e->is_str || !e->committed) return -1;
    return e->u8;
}

static const char *durable_str(const char *ns, const char *key)
{
    entry_t *e = find(ns, key);
    if (!e || !e->is_str || !e->committed) return NULL;
    return e->str;
}

static int commit_index(const char *ns_key)
{
    for (int i = 0; i < s_n_commits; i++) {
        if (strcmp(s_commit_log[i], ns_key) == 0) return i;
    }
    return -1;
}

/* ---- Tests ----------------------------------------------------------- */

static void test_erased_nvs_seeds_credentials_and_marks_provisioned(void)
{
    TEST_ASSERT_TRUE(test_api_seed_provisioning("BenchNet", "benchpass"));

    TEST_ASSERT_EQUAL_STRING("BenchNet", durable_str(NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_SSID));
    TEST_ASSERT_EQUAL_STRING("benchpass", durable_str(NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_PASS));
    TEST_ASSERT_EQUAL_INT(1, durable_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROVISIONED));
}

static void test_credentials_are_durable_before_the_flag(void)
{
    /* The portal's order: if power is lost between the two commits, a
     * provisioned flag never exists without credentials behind it. */
    test_api_seed_provisioning("BenchNet", "benchpass");

    char ssid_key[40], flag_key[40];
    snprintf(ssid_key, sizeof(ssid_key), "%s/%s", NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_SSID);
    snprintf(flag_key, sizeof(flag_key), "%s/%s", NVS_NS_DEVICE_CONFIG, NVS_KEY_PROVISIONED);
    int ssid_at = commit_index(ssid_key);
    int flag_at = commit_index(flag_key);
    TEST_ASSERT_NOT_EQUAL(-1, ssid_at);
    TEST_ASSERT_NOT_EQUAL(-1, flag_at);
    TEST_ASSERT_LESS_THAN(flag_at, ssid_at);
}

static void test_existing_credentials_without_flag_get_marked_provisioned(void)
{
    /* Portal residue: POST /api/wifi/connect saved these and left
     * provisioned to the download step. The old seed returned early here. */
    preload_str(NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_SSID, "HomeNet");
    preload_str(NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_PASS, "homepass");

    TEST_ASSERT_TRUE(test_api_seed_provisioning("BenchNet", "benchpass"));

    TEST_ASSERT_EQUAL_INT(1, durable_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROVISIONED));
    /* The saved credentials are the device's; the seed never overwrites them. */
    TEST_ASSERT_EQUAL_STRING("HomeNet", durable_str(NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_SSID));
    TEST_ASSERT_EQUAL_STRING("homepass", durable_str(NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_PASS));
}

static void test_existing_credentials_with_flag_zero_get_marked_provisioned(void)
{
    /* Only exactly 1 counts as provisioned (main.c is_provisioned()). */
    preload_str(NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_SSID, "HomeNet");
    preload_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROVISIONED, 0);

    TEST_ASSERT_TRUE(test_api_seed_provisioning("BenchNet", "benchpass"));

    TEST_ASSERT_EQUAL_INT(1, durable_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROVISIONED));
}

static void test_already_provisioned_writes_nothing(void)
{
    preload_str(NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_SSID, "HomeNet");
    preload_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROVISIONED, 1);

    TEST_ASSERT_TRUE(test_api_seed_provisioning("BenchNet", "benchpass"));

    TEST_ASSERT_EQUAL_INT(0, s_writes);
    TEST_ASSERT_EQUAL_INT(0, s_n_commits);
}

static void test_no_debug_ssid_and_no_credentials_writes_nothing(void)
{
    TEST_ASSERT_FALSE(test_api_seed_provisioning("", ""));

    TEST_ASSERT_EQUAL_INT(0, s_writes);
    TEST_ASSERT_EQUAL_INT(-1, durable_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROVISIONED));
}

static void test_first_connect_is_never_written(void)
{
    test_api_seed_provisioning("BenchNet", "benchpass");
    TEST_ASSERT_NULL(find(NVS_NS_DEVICE_CONFIG, NVS_KEY_FIRST_CONNECT));

    setUp();
    preload_str(NVS_NS_WIFI_CREDS, NVS_KEY_WIFI_SSID, "HomeNet");
    test_api_seed_provisioning("BenchNet", "benchpass");
    TEST_ASSERT_NULL(find(NVS_NS_DEVICE_CONFIG, NVS_KEY_FIRST_CONNECT));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_erased_nvs_seeds_credentials_and_marks_provisioned);
    RUN_TEST(test_credentials_are_durable_before_the_flag);
    RUN_TEST(test_existing_credentials_without_flag_get_marked_provisioned);
    RUN_TEST(test_existing_credentials_with_flag_zero_get_marked_provisioned);
    RUN_TEST(test_already_provisioned_writes_nothing);
    RUN_TEST(test_no_debug_ssid_and_no_credentials_writes_nothing);
    RUN_TEST(test_first_connect_is_never_written);
    return UNITY_END();
}
