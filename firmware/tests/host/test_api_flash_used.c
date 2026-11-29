// SPDX-License-Identifier: GPL-3.0-only
/**
 * BUG-480: GET /api/info's flash_used_bytes verifies the running image once.
 *
 * esp_image_verify hashes the whole image (610 ms on the bench) inside the API
 * mutex, so the number of calls is the bug. Same pattern as test_boot_validate.c:
 * shim the IDF call, then compile the real module in via #include.
 */

#include "unity.h"
#include "esp_err.h"

#include <stdint.h>
#include <stddef.h>

typedef struct {
    uint32_t address;
    size_t size;
} esp_partition_t;

#include "esp_image_format.h"

#define IMAGE_LEN      894520u
#define PARTITION_ADDR 0x110000u
#define PARTITION_SIZE 1310720u

static const esp_partition_t s_running = { PARTITION_ADDR, PARTITION_SIZE };

static int s_verify_calls;
static int s_verify_failures_left;
static esp_image_load_mode_t s_last_mode;
static esp_partition_pos_t s_last_pos;

esp_err_t esp_image_verify(esp_image_load_mode_t mode,
                           const esp_partition_pos_t *part,
                           esp_image_metadata_t *data)
{
    s_verify_calls++;
    s_last_mode = mode;
    s_last_pos = *part;
    if (s_verify_failures_left > 0) {
        s_verify_failures_left--;
        return ESP_FAIL;
    }
    data->image_len = IMAGE_LEN;
    return ESP_OK;
}

#include "api_flash_used.c"

void setUp(void)
{
    s_verify_calls = 0;
    s_verify_failures_left = 0;
    s_image_len = 0;
    s_verified = false;
    s_attempts = 0;
}

void tearDown(void) {}

/* The value contract: the same verify, of the running partition, as the route
 * has always made, and the image length it reports. */
static void test_first_call_verifies_the_running_partition(void)
{
    TEST_ASSERT_EQUAL_UINT32(IMAGE_LEN, api_flash_used_bytes(&s_running));
    TEST_ASSERT_EQUAL_INT(1, s_verify_calls);
    TEST_ASSERT_EQUAL_INT(ESP_IMAGE_VERIFY, s_last_mode);
    TEST_ASSERT_EQUAL_UINT32(PARTITION_ADDR, s_last_pos.offset);
    TEST_ASSERT_EQUAL_UINT32(PARTITION_SIZE, s_last_pos.size);
}

/* The bug itself: every request ran the verify. */
static void test_repeat_calls_do_not_verify_again(void)
{
    for (int i = 0; i < 1000; i++) {
        TEST_ASSERT_EQUAL_UINT32(IMAGE_LEN, api_flash_used_bytes(&s_running));
    }
    TEST_ASSERT_EQUAL_INT(1, s_verify_calls);
}

/* A transient failure reports what the route always reported on failure, and
 * does not stick: the next request gets the true figure, and caches it. */
static void test_transient_failure_falls_back_then_recovers(void)
{
    s_verify_failures_left = 1;
    TEST_ASSERT_EQUAL_UINT32(PARTITION_SIZE, api_flash_used_bytes(&s_running));
    TEST_ASSERT_EQUAL_UINT32(IMAGE_LEN, api_flash_used_bytes(&s_running));
    TEST_ASSERT_EQUAL_UINT32(IMAGE_LEN, api_flash_used_bytes(&s_running));
    TEST_ASSERT_EQUAL_INT(2, s_verify_calls);
}

/* An image that never verifies must not bring the per-request cost back. */
static void test_persistent_failure_stops_verifying(void)
{
    s_verify_failures_left = 1000;
    for (int i = 0; i < 100; i++) {
        TEST_ASSERT_EQUAL_UINT32(PARTITION_SIZE, api_flash_used_bytes(&s_running));
    }
    TEST_ASSERT_EQUAL_INT(VERIFY_MAX_ATTEMPTS, s_verify_calls);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_first_call_verifies_the_running_partition);
    RUN_TEST(test_repeat_calls_do_not_verify_again);
    RUN_TEST(test_transient_failure_falls_back_then_recovers);
    RUN_TEST(test_persistent_failure_stops_verifying);
    return UNITY_END();
}
