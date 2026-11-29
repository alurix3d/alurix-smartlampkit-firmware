// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Factory Reset Storage & Orchestration Host Tests (SH-22)
 *
 * Compiles the real firmware/shared/src/lamp_reset_storage.c and
 * firmware/shared/src/lamp_reset.c via #include. test_lamp_reset.c covers the
 * status-LED blink itself against the real status_led.c (SH-14) and stubs the
 * erasure out; this suite covers what that one stubs, verifying:
 *   - lamp_factory_erase_storage() deinitializes & erases NVS and erases the
 *     littlefs, coredump, and otadata partitions (and tolerates missing ones)
 *   - lamp_factory_erase_all() logs the reset reason, turns the effects engine
 *     off, stops the status-LED timer before it blinks, flashes the status LED
 *     10 cycles (100ms ON / 100ms OFF), and calls lamp_factory_erase_storage()
 *   - lamp_factory_reset() runs lamp_factory_erase_all(), waits 500ms, and
 *     triggers esp_restart().
 */

#include "unity.h"
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lamp_gpio.h"

#define HOST_EVENT_LOG_EXTERN 1

#include "esp_err.h"

/* ---- Partition & NVS flash shims ---- */
typedef int esp_partition_type_t;
typedef int esp_partition_subtype_t;
#define ESP_PARTITION_TYPE_DATA             1
#define ESP_PARTITION_SUBTYPE_ANY           0xFF
#define ESP_PARTITION_SUBTYPE_DATA_COREDUMP 0x03
#define ESP_PARTITION_SUBTYPE_DATA_OTA      0x00

typedef struct {
    esp_partition_type_t    type;
    esp_partition_subtype_t subtype;
    const char             *label;
    uint32_t                size;
} esp_partition_t;

static const esp_partition_t s_part_littlefs = {
    ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "littlefs", 0x20000
};
static const esp_partition_t s_part_coredump = {
    ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, "coredump", 0x10000
};
static const esp_partition_t s_part_otadata = {
    ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, "otadata", 0x2000
};

static bool s_hide_coredump = false;
static int  s_nvs_deinit_calls = 0;
static int  s_nvs_erase_calls  = 0;
static int  s_erased_littlefs  = 0;
static int  s_erased_coredump  = 0;
static int  s_erased_otadata   = 0;

static void nvs_flash_deinit(void) { s_nvs_deinit_calls++; }
static esp_err_t nvs_flash_erase(void)  { s_nvs_erase_calls++; return ESP_OK; }

static const esp_partition_t *esp_partition_find_first(
    esp_partition_type_t type, esp_partition_subtype_t subtype, const char *label)
{
    if (type != ESP_PARTITION_TYPE_DATA) return NULL;
    if (label && strcmp(label, "littlefs") == 0) return &s_part_littlefs;
    if (subtype == ESP_PARTITION_SUBTYPE_DATA_COREDUMP) {
        return s_hide_coredump ? NULL : &s_part_coredump;
    }
    if (subtype == ESP_PARTITION_SUBTYPE_DATA_OTA) return &s_part_otadata;
    return NULL;
}

static esp_err_t esp_partition_erase_range(const esp_partition_t *part,
                                      uint32_t offset, uint32_t size)
{
    TEST_ASSERT_NOT_NULL(part);
    TEST_ASSERT_EQUAL_UINT32(0, offset);
    TEST_ASSERT_EQUAL_UINT32(part->size, size);
    if (part == &s_part_littlefs) s_erased_littlefs++;
    if (part == &s_part_coredump) s_erased_coredump++;
    if (part == &s_part_otadata)  s_erased_otadata++;
    return ESP_OK;
}

/* ---- GPIO, FreeRTOS, Effects Engine, Event Log, and Restart shims ---- */
#define GPIO_MODE_OUTPUT 1
#define pdMS_TO_TICKS(ms) (ms)

static int      s_gpio_dir_pin    = -1;
static int      s_gpio_dir_mode   = -1;
static int      s_led_on_count    = 0;
static int      s_led_off_count   = 0;
static uint32_t s_total_delay_ms  = 0;
static uint32_t s_last_delay_ms   = 0;

static void gpio_set_direction(int pin, int mode)
{
    s_gpio_dir_pin = pin;
    s_gpio_dir_mode = mode;
}

static int s_status_led_stops = 0;
static int s_led_writes_at_stop = -1;

static void gpio_set_level(int pin, int level)
{
    TEST_ASSERT_EQUAL_INT(LAMP_GPIO_STATUS_LED, pin);
    if (level) s_led_on_count++;
    else       s_led_off_count++;
}

static void vTaskDelay(uint32_t ticks)
{
    s_total_delay_ms += ticks;
    s_last_delay_ms = ticks;
}

static char s_logged_tag[32];
static char s_logged_msg[128];

void event_log_write(const char *tag, const char *fmt, ...)
{
    strncpy(s_logged_tag, tag ? tag : "", sizeof(s_logged_tag) - 1);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_logged_msg, sizeof(s_logged_msg), fmt, ap);
    va_end(ap);
}

#include "effects_engine.h"
static int  s_fx_set_on_calls = 0;
static bool s_fx_last_on      = true;

esp_err_t effects_engine_set_on(bool on)
{
    s_fx_set_on_calls++;
    s_fx_last_on = on;
    return ESP_OK;
}

static jmp_buf s_restart_jmp;
static bool    s_use_restart_jmp = false;
static int     s_restart_calls   = 0;

#define esp_restart mock_esp_restart
static _Noreturn void mock_esp_restart(void)
{
    s_restart_calls++;
    if (s_use_restart_jmp) {
        longjmp(s_restart_jmp, 1);
    }
    while (1) {}
}

#include "lamp_reset_storage.c"
#include "lamp_reset.c"

/* lamp_reset.c references this weakly; a firmware without the status LED
 * driver leaves it NULL. Defined here (after that weak declaration, so the
 * definition is weak too, as in the firmware), it records when it ran. */
void status_led_stop(void)
{
    s_status_led_stops++;
    s_led_writes_at_stop = s_led_on_count + s_led_off_count;
}

void setUp(void)
{
    s_hide_coredump = false;
    s_nvs_deinit_calls = 0;
    s_nvs_erase_calls = 0;
    s_erased_littlefs = 0;
    s_erased_coredump = 0;
    s_erased_otadata = 0;
    s_gpio_dir_pin = -1;
    s_gpio_dir_mode = -1;
    s_led_on_count = 0;
    s_led_off_count = 0;
    s_total_delay_ms = 0;
    s_last_delay_ms = 0;
    s_logged_tag[0] = '\0';
    s_logged_msg[0] = '\0';
    s_fx_set_on_calls = 0;
    s_fx_last_on = true;
    s_use_restart_jmp = false;
    s_restart_calls = 0;
    s_status_led_stops = 0;
    s_led_writes_at_stop = -1;
}

void tearDown(void) {}

void test_factory_erase_storage_wipes_nvs_and_all_data_partitions(void)
{
    lamp_factory_erase_storage();
    TEST_ASSERT_EQUAL_INT(1, s_nvs_deinit_calls);
    TEST_ASSERT_EQUAL_INT(1, s_nvs_erase_calls);
    TEST_ASSERT_EQUAL_INT(1, s_erased_littlefs);
    TEST_ASSERT_EQUAL_INT(1, s_erased_coredump);
    TEST_ASSERT_EQUAL_INT(1, s_erased_otadata);
}

void test_factory_erase_storage_tolerates_missing_partition(void)
{
    s_hide_coredump = true;
    lamp_factory_erase_storage();
    TEST_ASSERT_EQUAL_INT(1, s_erased_littlefs);
    TEST_ASSERT_EQUAL_INT(0, s_erased_coredump);
    TEST_ASSERT_EQUAL_INT(1, s_erased_otadata);
}

void test_factory_erase_all_flashes_status_led_and_erases_storage(void)
{
    lamp_factory_erase_all("button", "10s hold");

    TEST_ASSERT_EQUAL_STRING("button", s_logged_tag);
    TEST_ASSERT_EQUAL_STRING("Factory reset: 10s hold", s_logged_msg);
    TEST_ASSERT_EQUAL_INT(1, s_fx_set_on_calls);
    TEST_ASSERT_FALSE(s_fx_last_on);

    /* SH-14: the pattern timer is stopped before the first blink write */
    TEST_ASSERT_EQUAL_INT(1, s_status_led_stops);
    TEST_ASSERT_EQUAL_INT(0, s_led_writes_at_stop);

    /* 10 blink cycles of 100ms ON + 100ms OFF = 2000ms total */
    TEST_ASSERT_EQUAL_INT(LAMP_GPIO_STATUS_LED, s_gpio_dir_pin);
    TEST_ASSERT_EQUAL_INT(GPIO_MODE_OUTPUT, s_gpio_dir_mode);
    TEST_ASSERT_EQUAL_INT(10, s_led_on_count);
    TEST_ASSERT_EQUAL_INT(10, s_led_off_count);
    TEST_ASSERT_EQUAL_UINT32(2000, s_total_delay_ms);

    /* And storage was wiped */
    TEST_ASSERT_EQUAL_INT(1, s_nvs_erase_calls);
    TEST_ASSERT_EQUAL_INT(1, s_erased_littlefs);
    TEST_ASSERT_EQUAL_INT(1, s_erased_otadata);
}

void test_factory_reset_delays_500ms_and_restarts(void)
{
    s_use_restart_jmp = true;
    if (setjmp(s_restart_jmp) == 0) {
        lamp_factory_reset("api", "user request");
        TEST_FAIL_MESSAGE("lamp_factory_reset returned without calling esp_restart()");
    }

    TEST_ASSERT_EQUAL_INT(1, s_restart_calls);
    /* 2000ms LED flash + 500ms pre-restart delay = 2500ms */
    TEST_ASSERT_EQUAL_UINT32(2500, s_total_delay_ms);
    TEST_ASSERT_EQUAL_UINT32(500, s_last_delay_ms);
    TEST_ASSERT_EQUAL_INT(1, s_nvs_erase_calls);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_factory_erase_storage_wipes_nvs_and_all_data_partitions);
    RUN_TEST(test_factory_erase_storage_tolerates_missing_partition);
    RUN_TEST(test_factory_erase_all_flashes_status_led_and_erases_storage);
    RUN_TEST(test_factory_reset_delays_500ms_and_restarts);
    return UNITY_END();
}
