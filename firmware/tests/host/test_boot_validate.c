// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot Validation & 3-Strike Fallback Unit Tests
 * (BUG-140)
 *
 * Spec: docs/ota-architecture.md §5 (D9.1–D9.4). These tests pin the
 * shared module's contract — EPISODE semantics (the rollback bootloader
 * gives a pending image exactly one boot, so strikes accumulate across
 * separate install episodes):
 *   - only a PENDING_VERIFY boot touches the counter; the limit is checked
 *     BEFORE incrementing, so every boot below the limit — including a
 *     healthy install arriving after failed episodes — gets its own
 *     validation chance (D9.2)
 *   - a counter at or above the limit at entry (three failed episodes, or
 *     a stale >= value left by a power cut mid-fallback) triggers the
 *     factory fallback: otadata erased (NVS preserved), counter cleared
 *     ONLY if the erase succeeded, restart requested
 *   - a VALID or UNDEFINED (serially-flashed) image never counts — a user
 *     power-cycling a healthy lamp must never march toward the portal
 *   - the 30 s validation task marks a pending image valid and clears the
 *     counter (D9.1); on a valid/undefined image it skips the mark but
 *     still clears
 *   - migration interplay: an absent counter key reads as 0 (a fresh /
 *     pre-BUG-140 NVS starts at episode 1, not garbage)
 *
 * Follows the test_ota_download.c pattern: shims first, then the REAL
 * module is compiled in via #include. The xTaskCreate shim captures the
 * validation task so tests run the 30 s window synchronously.
 */

#include "unity.h"
#include "esp_err.h"
#include "nvs.h"                /* mock — HOST_NVS_FULL_MOCK gives extern decls */
#include "lamp_nvs.h"

#include <stdint.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* =====================================================================
 * Shims — esp_ota_ops (image state machine)
 * ===================================================================== */

typedef enum {
    ESP_OTA_IMG_NEW            = 0x0,
    ESP_OTA_IMG_PENDING_VERIFY = 0x1,
    ESP_OTA_IMG_VALID          = 0x2,
    ESP_OTA_IMG_INVALID        = 0x3,
    ESP_OTA_IMG_ABORTED        = 0x4,
    ESP_OTA_IMG_UNDEFINED      = 0xFFFFFFFF,
} esp_ota_img_states_t;

typedef int esp_partition_type_t;
typedef int esp_partition_subtype_t;
#define ESP_PARTITION_TYPE_DATA        1
#define ESP_PARTITION_SUBTYPE_DATA_OTA 0x00

typedef struct {
    const char *label;
    unsigned long address;
    unsigned long size;
} esp_partition_t;

static esp_partition_t s_running_partition = { "ota_0", 0x110000, 1310720 };
static esp_partition_t s_otadata_partition = { "otadata", 0xD000, 8192 };
static bool s_running_missing = false;      /* esp_ota_get_running_partition → NULL */
static bool s_state_lookup_fails = false;   /* get_state_partition → ESP_FAIL */
static bool s_otadata_missing = false;

static esp_ota_img_states_t s_img_state = ESP_OTA_IMG_UNDEFINED;
static int s_mark_valid_calls = 0;
static esp_err_t s_mark_valid_result = ESP_OK;

static const esp_partition_t *esp_ota_get_running_partition(void)
{
    return s_running_missing ? NULL : &s_running_partition;
}

static esp_err_t esp_ota_get_state_partition(const esp_partition_t *part,
                                             esp_ota_img_states_t *state)
{
    (void)part;
    if (s_state_lookup_fails) return ESP_FAIL;
    *state = s_img_state;
    return ESP_OK;
}

static esp_err_t esp_ota_mark_app_valid_cancel_rollback(void)
{
    s_mark_valid_calls++;
    if (s_mark_valid_result == ESP_OK) {
        s_img_state = ESP_OTA_IMG_VALID;
    }
    return s_mark_valid_result;
}

/* =====================================================================
 * Shims — esp_partition (otadata erase capture)
 * ===================================================================== */

static int s_otadata_erase_calls = 0;
static esp_err_t s_erase_result = ESP_OK;
static unsigned long s_last_erase_offset = 1;
static unsigned long s_last_erase_size = 0;

static const esp_partition_t *esp_partition_find_first(
        esp_partition_type_t type, esp_partition_subtype_t subtype,
        const char *label)
{
    (void)label;
    if (type == ESP_PARTITION_TYPE_DATA &&
        subtype == ESP_PARTITION_SUBTYPE_DATA_OTA) {
        return s_otadata_missing ? NULL : &s_otadata_partition;
    }
    return NULL;
}

static esp_err_t esp_partition_erase_range(const esp_partition_t *part,
                                           unsigned long offset,
                                           unsigned long size)
{
    TEST_ASSERT_EQUAL_PTR_MESSAGE(&s_otadata_partition, part,
                                  "erased a partition other than otadata");
    s_otadata_erase_calls++;
    s_last_erase_offset = offset;
    s_last_erase_size = size;
    return s_erase_result;
}

/* =====================================================================
 * Shims — esp_system / FreeRTOS task API
 * ===================================================================== */

static int s_restart_calls = 0;
static void esp_restart(void)
{
    s_restart_calls++;
    /* Unlike the target, return — so the test can inspect state after. */
}

typedef int BaseType_t;
typedef unsigned int UBaseType_t;
typedef unsigned long TickType_t;
typedef void *TaskHandle_t;
#define pdPASS 1
#define pdFAIL 0
#define tskIDLE_PRIORITY 0
#ifndef pdMS_TO_TICKS
#define pdMS_TO_TICKS(ms) (ms)
#endif

typedef void (*TaskFunc_t)(void *);

static TaskFunc_t s_task_func = NULL;
static void *s_task_arg = NULL;
static char s_task_name[32];
static uint32_t s_task_stack = 0;
static UBaseType_t s_task_prio = 99;
static int s_task_create_calls = 0;
static int s_task_delete_calls = 0;
static BaseType_t s_task_create_result = pdPASS;
static unsigned long s_last_delay_ticks = 0;

/* Capture (do NOT run inline) so tests fire the 30 s window explicitly. */
static BaseType_t xTaskCreate(TaskFunc_t func, const char *name, uint32_t stack,
                              void *param, UBaseType_t prio, TaskHandle_t *handle_out)
{
    (void)handle_out;
    s_task_create_calls++;
    if (s_task_create_result != pdPASS) return s_task_create_result;
    s_task_func = func;
    s_task_arg = param;
    snprintf(s_task_name, sizeof(s_task_name), "%s", name);
    s_task_stack = stack;
    s_task_prio = prio;
    return pdPASS;
}

static void vTaskDelay(TickType_t ticks) { s_last_delay_ticks = ticks; }
static void vTaskDelete(TaskHandle_t task) { (void)task; s_task_delete_calls++; }

/** Run the captured validation task as the scheduler would. */
static void run_validation_task(void)
{
    TEST_ASSERT_NOT_NULL_MESSAGE(s_task_func, "no validation task captured");
    s_task_func(s_task_arg);
}

/* =====================================================================
 * In-memory NVS mock (u8 store, namespace-aware — test_nvs_migrate.c's)
 * ===================================================================== */

#define MOCK_MAX_ENTRIES 16

typedef struct {
    char    ns[16];
    char    key[16];
    uint8_t val;
    bool    used;
} mock_entry_t;

static mock_entry_t s_store[MOCK_MAX_ENTRIES];
static char s_open_ns[16];
static int  s_open_count;
static int  s_close_count;
static int  s_commit_count;
static esp_err_t s_open_result = ESP_OK;
static esp_err_t s_get_result = ESP_OK;
static esp_err_t s_set_result = ESP_OK;
static esp_err_t s_commit_result = ESP_OK;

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

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)mode;
    if (s_open_result != ESP_OK) return s_open_result;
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
    if (s_get_result != ESP_OK) return s_get_result;
    mock_entry_t *e = mock_find(s_open_ns, k);
    if (!e) return ESP_ERR_NVS_NOT_FOUND;
    *v = e->val;
    return ESP_OK;
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v)
{
    (void)h;
    if (s_set_result != ESP_OK) return s_set_result;
    mock_seed_u8(s_open_ns, k, v);
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    s_commit_count++;
    return s_commit_result;
}

/* =====================================================================
 * Shims — event_log & ESP_LOGW/ESP_LOGE serial capture
 * ===================================================================== */

static int  s_log_count;
static char s_last_log_tag[16];
static char s_last_log_msg[192];

void event_log_write(const char *tag, const char *format, ...)
{
    s_log_count++;
    snprintf(s_last_log_tag, sizeof(s_last_log_tag), "%s", tag);
    va_list args;
    va_start(args, format);
    vsnprintf(s_last_log_msg, sizeof(s_last_log_msg), format, args);
    va_end(args);
}

#define SERIAL_LOG_CAP 16
static int  s_serial_count;
static char s_serial_lines[SERIAL_LOG_CAP][192];

static void record_serial_log(const char *tag, const char *format, ...)
{
    (void)tag;
    if (s_serial_count >= SERIAL_LOG_CAP) return;
    va_list args;
    va_start(args, format);
    vsnprintf(s_serial_lines[s_serial_count],
              sizeof(s_serial_lines[s_serial_count]), format, args);
    va_end(args);
    s_serial_count++;
}

static bool serial_contains(const char *needle)
{
    for (int i = 0; i < s_serial_count; i++) {
        if (strstr(s_serial_lines[i], needle) != NULL) return true;
    }
    return false;
}

#include "esp_log.h"
#undef ESP_LOGW
#undef ESP_LOGE
#define ESP_LOGW(tag, fmt, ...) record_serial_log((tag), (fmt), ##__VA_ARGS__)
#define ESP_LOGE(tag, fmt, ...) record_serial_log((tag), (fmt), ##__VA_ARGS__)

/* =====================================================================
 * Module under test — the REAL implementation
 * ===================================================================== */

#include "lamp_boot_validate.c"

/* =====================================================================
 * Unity fixtures
 * ===================================================================== */

void setUp(void)
{
    memset(s_store, 0, sizeof(s_store));
    s_open_ns[0] = '\0';
    s_open_count = s_close_count = s_commit_count = 0;
    s_open_result = s_get_result = s_set_result = s_commit_result = ESP_OK;

    s_img_state = ESP_OTA_IMG_UNDEFINED;
    s_running_missing = false;
    s_state_lookup_fails = false;
    s_otadata_missing = false;
    s_mark_valid_calls = 0;
    s_mark_valid_result = ESP_OK;

    s_otadata_erase_calls = 0;
    s_erase_result = ESP_OK;
    s_last_erase_offset = 1;
    s_last_erase_size = 0;
    s_restart_calls = 0;

    s_task_func = NULL;
    s_task_arg = NULL;
    s_task_name[0] = '\0';
    s_task_stack = 0;
    s_task_prio = 99;
    s_task_create_calls = s_task_delete_calls = 0;
    s_task_create_result = pdPASS;
    s_last_delay_ticks = 0;

    s_log_count = 0;
    s_last_log_tag[0] = '\0';
    s_last_log_msg[0] = '\0';
    s_serial_count = 0;
    memset(s_serial_lines, 0, sizeof(s_serial_lines));
}

void tearDown(void)
{
    TEST_ASSERT_EQUAL_MESSAGE(s_open_count, s_close_count,
                              "nvs handle leaked (open != close)");
}

/* Convenience: current counter value (-1 = key absent). */
static int boot_fails(void)
{
    return mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS);
}

/* =====================================================================
 * Tests — 3-strike counter (lamp_boot_validate_early, D9.2)
 * ===================================================================== */

void test_pending_image_increments_counter(void)
{
    /* Migration interplay: absent key = 0 ⇒ first pending episode is 1. */
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    TEST_ASSERT_EQUAL(-1, boot_fails());

    TEST_ASSERT_FALSE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(1, boot_fails());
    TEST_ASSERT_GREATER_OR_EQUAL(1, s_commit_count);
    TEST_ASSERT_TRUE_MESSAGE(serial_contains("validation episode 1/3"),
        "committed strike must emit the validation episode serial line");
    TEST_ASSERT_EQUAL_MESSAGE(0, s_restart_calls, "no fallback below the limit");
    TEST_ASSERT_EQUAL(0, s_otadata_erase_calls);
}

void test_third_episode_still_gets_its_validation_chance(void)
{
    /* THE design correction: two failed episodes already recorded — the
     * third install must increment to 3 and PROCEED (check-then-increment),
     * not be killed at its first boot. A healthy image then validates. */
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS, 2);

    TEST_ASSERT_FALSE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL_MESSAGE(3, boot_fails(), "episode recorded");
    TEST_ASSERT_EQUAL_MESSAGE(0, s_restart_calls,
        "the current boot must get its own validation chance");
    TEST_ASSERT_EQUAL(0, s_otadata_erase_calls);

    /* ... and when it survives the window, the strikes are wiped. */
    TEST_ASSERT_EQUAL(ESP_OK, lamp_boot_validate_start());
    run_validation_task();
    TEST_ASSERT_EQUAL(1, s_mark_valid_calls);
    TEST_ASSERT_EQUAL(0, boot_fails());
}

void test_counter_at_limit_triggers_factory_fallback(void)
{
    /* Three failed episodes on record: the NEXT pending boot goes to the
     * portal — full otadata erase, counter reset, one event line, restart. */
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS, 3);

    TEST_ASSERT_TRUE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL_MESSAGE(1, s_otadata_erase_calls, "otadata must be erased");
    TEST_ASSERT_EQUAL(0, s_last_erase_offset);
    TEST_ASSERT_EQUAL(s_otadata_partition.size, s_last_erase_size);
    TEST_ASSERT_EQUAL_MESSAGE(1, s_restart_calls, "restart must be requested");
    TEST_ASSERT_EQUAL_MESSAGE(0, boot_fails(),
        "strikes are consumed by the completed fallback");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_log_count, "one event-log line");
    TEST_ASSERT_EQUAL_STRING("ota", s_last_log_tag);
}

void test_counter_above_limit_retries_fallback_not_increment(void)
{
    /* >= not ==: a stale count above the limit (power cut mid-fallback
     * after the counter write raced, or any corruption upward) must retry
     * the fallback, never increment past the limit and proceed. */
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS, 5);

    TEST_ASSERT_TRUE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(1, s_otadata_erase_calls);
    TEST_ASSERT_EQUAL(1, s_restart_calls);
    TEST_ASSERT_EQUAL(0, boot_fails());
}

void test_fallback_preserves_other_nvs_keys(void)
{
    /* §5: automatic fallback preserves NVS — only otadata is erased. */
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS, 3);
    mock_seed_u8(NVS_NS_WIFI_CREDS, "ssid", 0xAA);
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROVISIONED, 1);

    TEST_ASSERT_TRUE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(0xAA, mock_read_u8(NVS_NS_WIFI_CREDS, "ssid"));
    TEST_ASSERT_EQUAL(1, mock_read_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_PROVISIONED));
}

void test_fallback_erase_failure_keeps_counter_for_retry(void)
{
    /* Robustness: a failed otadata erase must NOT clear the counter — the
     * next un-validated boot retries the fallback. Restart still happens. */
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS, 3);
    s_erase_result = ESP_FAIL;

    TEST_ASSERT_TRUE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(1, s_otadata_erase_calls);
    TEST_ASSERT_EQUAL_MESSAGE(3, boot_fails(),
        "counter must survive a failed erase so the fallback retries");
    TEST_ASSERT_EQUAL(1, s_restart_calls);
}

void test_fallback_missing_otadata_keeps_counter_for_retry(void)
{
    /* Same treatment when the partition cannot even be found. */
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS, 3);
    s_otadata_missing = true;

    TEST_ASSERT_TRUE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(0, s_otadata_erase_calls);
    TEST_ASSERT_EQUAL(3, boot_fails());
    TEST_ASSERT_EQUAL(1, s_restart_calls);
}

void test_valid_image_never_increments(void)
{
    /* Power-cycling a healthy (validated) lamp is normal use. */
    s_img_state = ESP_OTA_IMG_VALID;

    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_FALSE(lamp_boot_validate_early());
    }

    TEST_ASSERT_EQUAL_MESSAGE(-1, boot_fails(), "counter must never be written");
    TEST_ASSERT_EQUAL(0, s_restart_calls);
    TEST_ASSERT_EQUAL(0, s_otadata_erase_calls);
}

void test_undefined_image_never_increments(void)
{
    /* Serially-flashed image (no rollback enforcement). */
    s_img_state = ESP_OTA_IMG_UNDEFINED;

    TEST_ASSERT_FALSE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(-1, boot_fails());
    TEST_ASSERT_EQUAL(0, s_restart_calls);
}

void test_no_otadata_entry_for_running_image_never_increments(void)
{
    /* Factory boot / pre-rollback bootloader: state lookup fails. */
    s_state_lookup_fails = true;

    TEST_ASSERT_FALSE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(-1, boot_fails());
    TEST_ASSERT_EQUAL(0, s_restart_calls);
}

/* =====================================================================
 * Tests — 30 s validation task (lamp_boot_validate_start, D9.1)
 * ===================================================================== */

void test_start_creates_dedicated_task(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, lamp_boot_validate_start());

    TEST_ASSERT_EQUAL(1, s_task_create_calls);
    TEST_ASSERT_EQUAL_STRING("boot_validate", s_task_name);
    TEST_ASSERT_EQUAL_MESSAGE(4096, s_task_stack,
        "dedicated 4096-byte stack — not the shared esp_timer task");
    TEST_ASSERT_EQUAL_MESSAGE(tskIDLE_PRIORITY + 1, s_task_prio, "low priority");
}

void test_start_reports_task_creation_failure(void)
{
    s_task_create_result = pdFAIL;
    TEST_ASSERT_EQUAL(ESP_FAIL, lamp_boot_validate_start());
}

void test_task_waits_full_window_then_marks_and_clears(void)
{
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    lamp_boot_validate_early();                 /* episode → 1 */
    TEST_ASSERT_EQUAL(1, boot_fails());
    TEST_ASSERT_EQUAL(ESP_OK, lamp_boot_validate_start());

    run_validation_task();

    TEST_ASSERT_EQUAL_MESSAGE(30000, s_last_delay_ticks,
        "task must sleep the full 30 s window before judging");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_mark_valid_calls,
        "pending image must be marked good at 30 s crash-free");
    TEST_ASSERT_EQUAL_MESSAGE(0, boot_fails(), "counter cleared on mark-valid");
    TEST_ASSERT_EQUAL_MESSAGE(1, s_log_count, "one 'marked good' event line");
    TEST_ASSERT_EQUAL_STRING("ota", s_last_log_tag);
    TEST_ASSERT_EQUAL_MESSAGE(1, s_task_delete_calls, "task deletes itself");
}

void test_task_mark_valid_failure_reaches_the_event_log(void)
{
    /* BUG-343: a failed mark-valid means the bootloader rolls back on the
     * next boot. It used to be a serial-only ESP_LOGW with a raw hex code;
     * a beta tester's /api/log must carry it, in words. */
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    lamp_boot_validate_early();
    TEST_ASSERT_EQUAL(ESP_OK, lamp_boot_validate_start());
    s_mark_valid_result = ESP_ERR_INVALID_STATE;

    run_validation_task();

    TEST_ASSERT_EQUAL(1, s_mark_valid_calls);
    TEST_ASSERT_EQUAL_MESSAGE(1, s_log_count, "the failure is one event line");
    TEST_ASSERT_EQUAL_STRING("ota", s_last_log_tag);
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "could not mark image good"));
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(s_last_log_msg, "invalid state"),
        "the code is rendered by lamp_err_str, not as hex");
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "roll back"));
    TEST_ASSERT_NULL(strstr(s_last_log_msg, "UNKNOWN"));
}

void test_task_on_undefined_skips_mark_but_clears_counter(void)
{
    /* Serially-flashed image with a stale counter left over from an
     * interrupted OTA episode: 30 s crash-free must still zero it. */
    s_img_state = ESP_OTA_IMG_UNDEFINED;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS, 2);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_boot_validate_start());

    run_validation_task();

    TEST_ASSERT_EQUAL_MESSAGE(0, s_mark_valid_calls,
        "no mark call for a non-pending image");
    TEST_ASSERT_EQUAL_MESSAGE(0, boot_fails(), "counter still cleared");
    TEST_ASSERT_EQUAL_MESSAGE(0, s_log_count,
        "skip path logs at debug level only — no event-log line");
    TEST_ASSERT_EQUAL(1, s_task_delete_calls);
}

void test_task_on_already_valid_skips_mark_but_clears_counter(void)
{
    /* e.g. ESPHome: safe_mode marked the image before the shared task. */
    s_img_state = ESP_OTA_IMG_VALID;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS, 1);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_boot_validate_start());

    run_validation_task();

    TEST_ASSERT_EQUAL(0, s_mark_valid_calls);
    TEST_ASSERT_EQUAL(0, boot_fails());
}

void test_successful_ota_cycle_leaves_no_stale_strikes(void)
{
    /* Three OTAs in a row, each validated: the counter must never
     * accumulate across episodes (a stale count would send a later
     * healthy update toward the portal). */
    for (int ota = 0; ota < 3; ota++) {
        s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
        s_task_func = NULL;
        TEST_ASSERT_FALSE(lamp_boot_validate_early());
        TEST_ASSERT_EQUAL(1, boot_fails());     /* never reaches 2 */
        TEST_ASSERT_EQUAL(ESP_OK, lamp_boot_validate_start());
        run_validation_task();                  /* marks valid, clears */
        TEST_ASSERT_EQUAL(0, boot_fails());
    }
    TEST_ASSERT_EQUAL(0, s_restart_calls);
    TEST_ASSERT_EQUAL(0, s_otadata_erase_calls);
}

/* =====================================================================
 * Tests — NVS error handling on strike persistence (BUG-479)
 * ===================================================================== */

void test_early_nvs_open_failure_logs_and_does_not_leak(void)
{
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    s_open_result = 0x1101; /* ESP_ERR_NVS_NOT_INITIALIZED */

    TEST_ASSERT_FALSE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(0, s_open_count);
    TEST_ASSERT_EQUAL(0, s_close_count);
    TEST_ASSERT_EQUAL(1, s_log_count);
    TEST_ASSERT_EQUAL_STRING("ota", s_last_log_tag);
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "storage not initialized"));
    TEST_ASSERT_FALSE(serial_contains("validation episode"));
}

void test_early_nvs_get_error_logs_and_treats_as_zero(void)
{
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    s_get_result = ESP_FAIL;

    TEST_ASSERT_FALSE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(1, boot_fails());
    TEST_ASSERT_EQUAL(1, s_log_count);
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "read failed"));
    TEST_ASSERT_TRUE(serial_contains("validation episode 1/3"));
}

void test_early_nvs_set_failure_logs_and_skips_episode_line(void)
{
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    s_set_result = 0x1105; /* ESP_ERR_NVS_NOT_ENOUGH_SPACE */

    TEST_ASSERT_FALSE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(0, s_commit_count);
    TEST_ASSERT_EQUAL(1, s_log_count);
    TEST_ASSERT_EQUAL_STRING("ota", s_last_log_tag);
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "write failed"));
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "storage full"));
    TEST_ASSERT_FALSE_MESSAGE(serial_contains("validation episode"),
        "failed strike write must not emit validation episode line");
    TEST_ASSERT_TRUE(serial_contains("not persisted"));
}

void test_early_nvs_commit_failure_logs_and_skips_episode_line(void)
{
    s_img_state = ESP_OTA_IMG_PENDING_VERIFY;
    s_commit_result = ESP_FAIL;

    TEST_ASSERT_FALSE(lamp_boot_validate_early());

    TEST_ASSERT_EQUAL(1, s_commit_count);
    TEST_ASSERT_EQUAL(1, s_log_count);
    TEST_ASSERT_EQUAL_STRING("ota", s_last_log_tag);
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "commit failed"));
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "failed (-1)"));
    TEST_ASSERT_FALSE_MESSAGE(serial_contains("validation episode"),
        "failed strike commit must not emit validation episode line");
    TEST_ASSERT_TRUE(serial_contains("not persisted"));
}

void test_task_clear_nvs_commit_failure_logs_and_closes_handle(void)
{
    s_img_state = ESP_OTA_IMG_VALID;
    mock_seed_u8(NVS_NS_DEVICE_CONFIG, NVS_KEY_BOOT_FAILS, 2);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_boot_validate_start());
    s_commit_result = 0x1104; /* ESP_ERR_NVS_READ_ONLY */

    run_validation_task();

    TEST_ASSERT_EQUAL(1, s_commit_count);
    TEST_ASSERT_EQUAL(1, s_log_count);
    TEST_ASSERT_EQUAL_STRING("ota", s_last_log_tag);
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "commit failed"));
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "storage read-only"));
}

void test_task_clear_nvs_open_failure_logs_and_does_not_leak(void)
{
    s_img_state = ESP_OTA_IMG_VALID;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_boot_validate_start());
    s_open_result = 0x1104; /* ESP_ERR_NVS_READ_ONLY */

    run_validation_task();

    TEST_ASSERT_EQUAL(0, s_open_count);
    TEST_ASSERT_EQUAL(0, s_close_count);
    TEST_ASSERT_EQUAL(1, s_log_count);
    TEST_ASSERT_EQUAL_STRING("ota", s_last_log_tag);
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "Cannot open NVS"));
    TEST_ASSERT_NOT_NULL(strstr(s_last_log_msg, "storage read-only"));
}

/* =====================================================================
 * Runner
 * ===================================================================== */

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_pending_image_increments_counter);
    RUN_TEST(test_third_episode_still_gets_its_validation_chance);
    RUN_TEST(test_counter_at_limit_triggers_factory_fallback);
    RUN_TEST(test_counter_above_limit_retries_fallback_not_increment);
    RUN_TEST(test_fallback_preserves_other_nvs_keys);
    RUN_TEST(test_fallback_erase_failure_keeps_counter_for_retry);
    RUN_TEST(test_fallback_missing_otadata_keeps_counter_for_retry);
    RUN_TEST(test_valid_image_never_increments);
    RUN_TEST(test_undefined_image_never_increments);
    RUN_TEST(test_no_otadata_entry_for_running_image_never_increments);

    RUN_TEST(test_start_creates_dedicated_task);
    RUN_TEST(test_start_reports_task_creation_failure);
    RUN_TEST(test_task_waits_full_window_then_marks_and_clears);
    RUN_TEST(test_task_mark_valid_failure_reaches_the_event_log);
    RUN_TEST(test_task_on_undefined_skips_mark_but_clears_counter);
    RUN_TEST(test_task_on_already_valid_skips_mark_but_clears_counter);
    RUN_TEST(test_successful_ota_cycle_leaves_no_stale_strikes);

    RUN_TEST(test_early_nvs_open_failure_logs_and_does_not_leak);
    RUN_TEST(test_early_nvs_get_error_logs_and_treats_as_zero);
    RUN_TEST(test_early_nvs_set_failure_logs_and_skips_episode_line);
    RUN_TEST(test_early_nvs_commit_failure_logs_and_skips_episode_line);
    RUN_TEST(test_task_clear_nvs_commit_failure_logs_and_closes_handle);
    RUN_TEST(test_task_clear_nvs_open_failure_logs_and_does_not_leak);

    return UNITY_END();
}
