// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot counter tests (BUG-27)
 *
 * lamp_boot_count_increment() is the one shared implementation of "how many
 * times has this board booted". Compiles the REAL module against an
 * in-memory NVS (HOST_NVS_FULL_MOCK) so the read-increment-write-commit
 * sequence, the fresh-device case and the failure contract (0, never a
 * stale value) are pinned on the host.
 */

#include "unity.h"
#include "esp_err.h"
#include "nvs.h"
#include "lamp_nvs.h"
#include "lamp_boot_count.h"

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* ---- In-memory NVS: one namespace, one u32 key --------------------- */

static char     s_open_ns[32];
static char     s_key[32];
static uint32_t s_value;
static bool     s_present;
static bool     s_fail_open;
static bool     s_fail_set;
static bool     s_fail_commit;
static int      s_commits;
static int      s_opens;
static int      s_closes;

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)mode;
    if (s_fail_open) return ESP_ERR_NVS_NOT_FOUND;
    snprintf(s_open_ns, sizeof(s_open_ns), "%s", ns);
    s_opens++;
    *h = 1;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h) { (void)h; s_closes++; }

esp_err_t nvs_get_u32(nvs_handle_t h, const char *k, uint32_t *v)
{
    (void)h;
    if (!s_present || strcmp(k, s_key) != 0) return ESP_ERR_NVS_NOT_FOUND;
    *v = s_value;
    return ESP_OK;
}

esp_err_t nvs_set_u32(nvs_handle_t h, const char *k, uint32_t v)
{
    (void)h;
    if (s_fail_set) return ESP_FAIL;
    snprintf(s_key, sizeof(s_key), "%s", k);
    s_value = v;
    s_present = true;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    if (s_fail_commit) return ESP_FAIL;
    s_commits++;
    return ESP_OK;
}

/* Unused by the module; declared by the mock header. */
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *l)
{ (void)h; (void)k; (void)v; (void)l; return ESP_ERR_NVS_NOT_FOUND; }
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t l)
{ (void)h; (void)k; (void)v; (void)l; return ESP_OK; }

void setUp(void)
{
    memset(s_open_ns, 0, sizeof(s_open_ns));
    memset(s_key, 0, sizeof(s_key));
    s_value = 0; s_present = false;
    s_fail_open = s_fail_set = s_fail_commit = false;
    s_commits = s_opens = s_closes = 0;
}
void tearDown(void) {}

/* ---- Tests ----------------------------------------------------------- */

static void test_fresh_device_first_boot_is_one(void)
{
    TEST_ASSERT_EQUAL_UINT32(1, lamp_boot_count_increment());
    TEST_ASSERT_TRUE(s_present);
    TEST_ASSERT_EQUAL_UINT32(1, s_value);
    TEST_ASSERT_EQUAL_INT(1, s_commits);
}

static void test_increments_and_persists_across_calls(void)
{
    lamp_boot_count_increment();
    lamp_boot_count_increment();
    TEST_ASSERT_EQUAL_UINT32(3, lamp_boot_count_increment());
    TEST_ASSERT_EQUAL_UINT32(3, s_value);
    TEST_ASSERT_EQUAL_UINT32(3, lamp_boot_count_get());
}

static void test_uses_the_shared_contract_key_and_namespace(void)
{
    /* The whole point: every firmware counts under the SAME key, in the
     * namespace zigbee already used, so a protocol switch keeps the count. */
    lamp_boot_count_increment();
    TEST_ASSERT_EQUAL_STRING(NVS_NS_DEVICE_CONFIG, s_open_ns);
    TEST_ASSERT_EQUAL_STRING(NVS_KEY_BOOT_COUNT, s_key);
}

static void test_continues_from_a_pre_existing_count(void)
{
    /* A board that already ran the zigbee inline counter carries a value. */
    snprintf(s_key, sizeof(s_key), "%s", NVS_KEY_BOOT_COUNT);
    s_value = 41; s_present = true;
    TEST_ASSERT_EQUAL_UINT32(42, lamp_boot_count_increment());
}

static void test_every_open_is_closed(void)
{
    lamp_boot_count_increment();
    lamp_boot_count_get();
    s_fail_set = true;
    lamp_boot_count_increment();
    TEST_ASSERT_EQUAL_INT(s_opens, s_closes);
}

static void test_failures_report_zero_never_a_stale_count(void)
{
    snprintf(s_key, sizeof(s_key), "%s", NVS_KEY_BOOT_COUNT);
    s_value = 7; s_present = true;

    s_fail_open = true;
    TEST_ASSERT_EQUAL_UINT32(0, lamp_boot_count_increment());
    TEST_ASSERT_EQUAL_UINT32(0, lamp_boot_count_get());
    s_fail_open = false;

    s_fail_set = true;
    TEST_ASSERT_EQUAL_UINT32(0, lamp_boot_count_increment());
    s_fail_set = false;

    s_fail_commit = true;
    TEST_ASSERT_EQUAL_UINT32(0, lamp_boot_count_increment());
}

static void test_get_does_not_modify(void)
{
    lamp_boot_count_increment();
    int commits = s_commits;
    TEST_ASSERT_EQUAL_UINT32(1, lamp_boot_count_get());
    TEST_ASSERT_EQUAL_UINT32(1, lamp_boot_count_get());
    TEST_ASSERT_EQUAL_INT(commits, s_commits);
    TEST_ASSERT_EQUAL_UINT32(1, s_value);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_fresh_device_first_boot_is_one);
    RUN_TEST(test_increments_and_persists_across_calls);
    RUN_TEST(test_uses_the_shared_contract_key_and_namespace);
    RUN_TEST(test_continues_from_a_pre_existing_count);
    RUN_TEST(test_every_open_is_closed);
    RUN_TEST(test_failures_report_zero_never_a_stale_count);
    RUN_TEST(test_get_does_not_modify);
    return UNITY_END();
}
