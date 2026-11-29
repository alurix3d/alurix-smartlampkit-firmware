// SPDX-License-Identifier: GPL-3.0-only
/**
 * Host tests for the shared factory-reset erasure (REQ §9.3, BUG-350, EH-04).
 *
 * ESPHome's 10-second hold used to carry its own copy of the erasure so it
 * could check each result (BUG-350); the shared lamp_factory_erase_storage()
 * the C firmwares run ignored them. lamp_factory_erase_storage_checked() is
 * now the one erasure, reporting each partition's result, and ESPHome calls
 * it. These cases pin that every erase is attempted and every failure comes
 * back, so a partial wipe cannot look like a clean one.
 *
 * The REAL lamp_reset_storage.c is compiled in via #include, against a fake
 * partition table and a recorded NVS/flash call log.
 */

#include "unity.h"
#include "esp_err.h"

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

/* ── esp_partition / nvs_flash surface ──────────────────────────────────── */

typedef int esp_partition_type_t;
typedef int esp_partition_subtype_t;
#define ESP_PARTITION_TYPE_DATA             1
#define ESP_PARTITION_SUBTYPE_DATA_OTA      0x00
#define ESP_PARTITION_SUBTYPE_DATA_COREDUMP 0x03
#define ESP_PARTITION_SUBTYPE_ANY           0xff

typedef struct {
    const char *label;
    uint32_t    address;
    uint32_t    size;
} esp_partition_t;

enum { P_LITTLEFS, P_COREDUMP, P_OTADATA, P_COUNT };

static esp_partition_t s_parts[P_COUNT] = {
    [P_LITTLEFS] = { "littlefs", 0x3C0000, 0x40000 },
    [P_COREDUMP] = { "coredump", 0x3B0000, 0x10000 },
    [P_OTADATA]  = { "otadata",  0x00D000, 0x2000  },
};
static bool      s_missing[P_COUNT];
static esp_err_t s_erase_result[P_COUNT];
static int       s_erased[P_COUNT];
static esp_err_t s_nvs_erase_result;

/* Order of calls, to check NVS is deinitialised before it is erased. */
#define MAX_CALLS 16
static const char *s_calls[MAX_CALLS];
static int         s_ncalls;
static void record(const char *what)
{
    if (s_ncalls < MAX_CALLS) s_calls[s_ncalls++] = what;
}

static esp_err_t nvs_flash_deinit(void) { record("nvs_deinit"); return ESP_OK; }
static esp_err_t nvs_flash_erase(void)  { record("nvs_erase");  return s_nvs_erase_result; }

static const esp_partition_t *esp_partition_find_first(
        esp_partition_type_t type, esp_partition_subtype_t subtype, const char *label)
{
    TEST_ASSERT_EQUAL_INT(ESP_PARTITION_TYPE_DATA, type);
    int i = -1;
    if (subtype == ESP_PARTITION_SUBTYPE_ANY && label && strcmp(label, "littlefs") == 0) {
        i = P_LITTLEFS;
    } else if (subtype == ESP_PARTITION_SUBTYPE_DATA_COREDUMP && !label) {
        i = P_COREDUMP;
    } else if (subtype == ESP_PARTITION_SUBTYPE_DATA_OTA && !label) {
        i = P_OTADATA;
    }
    TEST_ASSERT_TRUE_MESSAGE(i >= 0, "looked up a partition the erasure should not touch");
    return s_missing[i] ? NULL : &s_parts[i];
}

static esp_err_t esp_partition_erase_range(const esp_partition_t *part,
                                           size_t offset, size_t size)
{
    int i = (int)(part - s_parts);
    TEST_ASSERT_TRUE(i >= 0 && i < P_COUNT);
    /* The whole partition, every time. */
    TEST_ASSERT_EQUAL_UINT32(0, offset);
    TEST_ASSERT_EQUAL_UINT32(part->size, size);
    s_erased[i]++;
    record(part->label);
    return s_erase_result[i];
}

/* ── The module under test ──────────────────────────────────────────────── */

#include "lamp_reset_storage.c"

void setUp(void)
{
    memset(s_missing, 0, sizeof(s_missing));
    memset(s_erased, 0, sizeof(s_erased));
    for (int i = 0; i < P_COUNT; i++) s_erase_result[i] = ESP_OK;
    s_nvs_erase_result = ESP_OK;
    s_ncalls = 0;
}

void tearDown(void) {}

static void assert_every_store_erased_once(void)
{
    for (int i = 0; i < P_COUNT; i++) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(s_missing[i] ? 0 : 1, s_erased[i], s_parts[i].label);
    }
    TEST_ASSERT_EQUAL_STRING("nvs_deinit", s_calls[0]);
    TEST_ASSERT_EQUAL_STRING("nvs_erase",  s_calls[1]);
}

void test_clean_wipe_reports_ok_for_every_partition(void)
{
    lamp_factory_erase_result_t r = lamp_factory_erase_storage_checked();

    TEST_ASSERT_EQUAL_INT(ESP_OK, r.nvs);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.littlefs);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.coredump);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.otadata);
    assert_every_store_erased_once();
}

void test_failed_nvs_erase_is_reported_and_the_rest_still_erased(void)
{
    s_nvs_erase_result = ESP_FAIL;

    lamp_factory_erase_result_t r = lamp_factory_erase_storage_checked();

    TEST_ASSERT_EQUAL_INT(ESP_FAIL, r.nvs);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.littlefs);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.coredump);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.otadata);
    assert_every_store_erased_once();
}

void test_failed_otadata_erase_is_reported(void)
{
    /* otadata is what sends the next boot to the setup portal: its failure
     * is the one a caller most needs to see. */
    s_erase_result[P_OTADATA] = ESP_ERR_INVALID_STATE;

    lamp_factory_erase_result_t r = lamp_factory_erase_storage_checked();

    TEST_ASSERT_EQUAL_INT(ESP_OK, r.nvs);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.littlefs);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.coredump);
    TEST_ASSERT_EQUAL_INT(ESP_ERR_INVALID_STATE, r.otadata);
    assert_every_store_erased_once();
}

void test_failed_littlefs_erase_does_not_stop_the_later_erases(void)
{
    s_erase_result[P_LITTLEFS] = ESP_FAIL;

    lamp_factory_erase_result_t r = lamp_factory_erase_storage_checked();

    TEST_ASSERT_EQUAL_INT(ESP_FAIL, r.littlefs);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.coredump);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.otadata);
    assert_every_store_erased_once();
}

void test_missing_partition_is_reported_not_found(void)
{
    s_missing[P_COREDUMP] = true;

    lamp_factory_erase_result_t r = lamp_factory_erase_storage_checked();

    TEST_ASSERT_EQUAL_INT(ESP_ERR_NOT_FOUND, r.coredump);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.littlefs);
    TEST_ASSERT_EQUAL_INT(ESP_OK, r.otadata);
    assert_every_store_erased_once();
}

void test_unchecked_erasure_still_erases_every_store(void)
{
    /* What the setup portal and the C firmwares call: unchanged behaviour. */
    s_erase_result[P_LITTLEFS] = ESP_FAIL;

    lamp_factory_erase_storage();

    assert_every_store_erased_once();
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_clean_wipe_reports_ok_for_every_partition);
    RUN_TEST(test_failed_nvs_erase_is_reported_and_the_rest_still_erased);
    RUN_TEST(test_failed_otadata_erase_is_reported);
    RUN_TEST(test_failed_littlefs_erase_does_not_stop_the_later_erases);
    RUN_TEST(test_missing_partition_is_reported_not_found);
    RUN_TEST(test_unchecked_erasure_still_erases_every_store);
    return UNITY_END();
}
