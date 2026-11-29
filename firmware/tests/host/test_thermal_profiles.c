// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Thermal Profiles & Manager Runtime Unit Tests
 *
 * BUG-57 & BUG-58: Tests the real thermal_manager.c micro-throttle algorithm,
 * enclosure thresholds, NTC fault detection boundaries, BUG-221 glitch guard,
 * NVS configuration overrides, and thermal event ring rotation.
 */

#include "unity.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

#define CONFIG_SMARTLAMP_TEST_API 1
#define HOST_NVS_FULL_MOCK 1
#define HOST_EVENT_LOG_EXTERN 1

#include "thermal_manager.h"
#include "lamp_gpio.h"

typedef void *TaskHandle_t;
typedef int   BaseType_t;
#define pdPASS 1
#define pdFAIL 0
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) (ms)
#define configTICK_RATE_HZ 1000

static uint32_t s_mock_ticks = 0;
static BaseType_t s_task_create_rc = pdPASS;

static BaseType_t xTaskCreate(void *fn, const char *name, int stack,
                              void *param, int prio, TaskHandle_t *handle)
{
    (void)fn; (void)name; (void)stack; (void)param; (void)prio; (void)handle;
    return s_task_create_rc;
}
static void vTaskDelay(uint32_t ticks) { (void)ticks; }
static uint32_t xTaskGetTickCount(void) { return s_mock_ticks; }

/* ---- In-memory NVS mock for thermal_manager.c ---- */
#include "nvs.h"
#include "lamp_nvs.h"

static bool    s_nvs_has_offset      = false;
static int8_t  s_nvs_offset_tenths   = 0;
static bool    s_nvs_has_enclosure   = false;
static char    s_nvs_enclosure[16]   = {0};
static bool    s_nvs_has_therm_mode  = false;
static uint8_t s_nvs_therm_mode      = 0;
static bool    s_nvs_has_cust_thresh = false;
static uint8_t s_nvs_cust_thresh     = 60;

static uint8_t s_nvs_log_blob[1024];
static size_t  s_nvs_log_blob_len    = 0;

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)ns; (void)mode;
    *h = 1;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }

esp_err_t nvs_get_i8(nvs_handle_t h, const char *k, int8_t *v)
{
    (void)h;
    if (strcmp(k, NVS_KEY_TEMP_OFFSET) == 0 && s_nvs_has_offset) {
        *v = s_nvs_offset_tenths;
        return ESP_OK;
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v)
{
    (void)h;
    if (strcmp(k, NVS_KEY_THERM_MODE) == 0 && s_nvs_has_therm_mode) {
        *v = s_nvs_therm_mode;
        return ESP_OK;
    }
    if (strcmp(k, NVS_KEY_CUSTOM_THRESH) == 0 && s_nvs_has_cust_thresh) {
        *v = s_nvs_cust_thresh;
        return ESP_OK;
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *l)
{
    (void)h;
    if (strcmp(k, NVS_KEY_ENCLOSURE) == 0 && s_nvs_has_enclosure) {
        strncpy(v, s_nvs_enclosure, *l - 1);
        v[*l - 1] = '\0';
        *l = strlen(v) + 1;
        return ESP_OK;
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *l)
{
    (void)h;
    if (strcmp(k, NVS_KEY_THERMAL_LOGS) == 0 && s_nvs_log_blob_len > 0) {
        size_t copy_len = (s_nvs_log_blob_len < *l) ? s_nvs_log_blob_len : *l;
        memcpy(v, s_nvs_log_blob, copy_len);
        *l = copy_len;
        return ESP_OK;
    }
    return ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t l)
{
    (void)h;
    if (strcmp(k, NVS_KEY_THERMAL_LOGS) == 0 && l <= sizeof(s_nvs_log_blob)) {
        memcpy(s_nvs_log_blob, v, l);
        s_nvs_log_blob_len = l;
        return ESP_OK;
    }
    return ESP_FAIL;
}

static char s_last_event_msg[192];
static int  s_event_log_count = 0;

void event_log_write(const char *tag, const char *fmt, ...)
{
    (void)tag;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s_last_event_msg, sizeof(s_last_event_msg), fmt, ap);
    va_end(ap);
    s_event_log_count++;
}

#include "thermal_manager.c"

void setUp(void)
{
    s_mock_ticks = 0;
    s_task_create_rc = pdPASS;
    s_nvs_has_offset = false;
    s_nvs_has_enclosure = false;
    s_nvs_has_therm_mode = false;
    s_nvs_has_cust_thresh = false;
    s_nvs_log_blob_len = 0;
    memset(s_nvs_log_blob, 0, sizeof(s_nvs_log_blob));
    s_last_event_msg[0] = '\0';
    s_event_log_count = 0;
    g_mock_adc_new_unit_err = ESP_OK;
    g_mock_adc_config_err = ESP_OK;
    g_mock_adc_read_err = ESP_OK;
    g_mock_adc_cali_err = ESP_OK;
    g_mock_adc_sample_count = 0;
    g_mock_adc_sample_idx = 0;
    g_mock_adc_default_mv = 1650;
    thermal_manager_clear_mock_temp();
    thermal_manager_clear_mock_adc();
    /* The poll loop's state is file-static in thermal_manager.c and the
     * firmware initialises it once, at boot; give every test that boot. */
    s_temp_c = 0.0f;
    s_cap = 1.0f;
    s_faulted = false;
    s_throttling = false;
    s_was_throttling = false;
    memset(&s_guard, 0, sizeof(s_guard));
    TEST_ASSERT_EQUAL(ESP_OK, thermal_manager_init(false));
}

void tearDown(void)
{
    thermal_manager_clear_mock_temp();
    thermal_manager_clear_mock_adc();
}

/* =========================================================================
 * BUG-57: Enclosure Profiles & Micro-Throttle (via real thermal_manager.c)
 * ========================================================================= */

void test_pla_target_is_60c(void)
{
    TEST_ASSERT_EQUAL_FLOAT(60.0f, THERMAL_TARGET_PLA);
    TEST_ASSERT_EQUAL(ESP_OK, thermal_manager_init(false));
    TEST_ASSERT_FALSE(thermal_manager_is_high_temp_profile());
    TEST_ASSERT_EQUAL_FLOAT(60.0f, s_target_temp);
}

void test_hi_target_is_70c(void)
{
    TEST_ASSERT_EQUAL_FLOAT(70.0f, THERMAL_TARGET_HI);
    TEST_ASSERT_EQUAL(ESP_OK, thermal_manager_init(true));
    TEST_ASSERT_TRUE(thermal_manager_is_high_temp_profile());
    TEST_ASSERT_EQUAL_FLOAT(70.0f, s_target_temp);
}

void test_hysteresis_is_2c(void)
{
    TEST_ASSERT_EQUAL_FLOAT(2.0f, THERMAL_HYSTERESIS);
}

void test_emergency_temp_is_80c(void)
{
    TEST_ASSERT_EQUAL_FLOAT(80.0f, THERMAL_EMERGENCY_TEMP);
}

void test_min_cap_is_10_percent(void)
{
    TEST_ASSERT_EQUAL_FLOAT(0.10f, THERMAL_MIN_CAP);
}

void test_throttle_step_down_above_target(void)
{
    thermal_manager_set_mock_temp(61.0f);
    thermal_poll_step();
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 1.0f - THERMAL_STEP, thermal_manager_get_cap());
    TEST_ASSERT_EQUAL_UINT8(99, thermal_manager_get_cap_pct());
    TEST_ASSERT_TRUE(thermal_manager_is_throttling());
    TEST_ASSERT_FLOAT_WITHIN(0.01f, 61.0f, thermal_manager_get_temp());
}

void test_throttle_step_up_below_band(void)
{
    /* Throttle down twice first */
    thermal_manager_set_mock_temp(61.0f);
    thermal_poll_step();
    thermal_poll_step();
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 1.0f - 2.0f * THERMAL_STEP, thermal_manager_get_cap());

    /* target 60, hyst 2 => band is 58 to 60. Temp 57 is below band */
    thermal_manager_set_mock_temp(57.0f);
    thermal_poll_step();
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 1.0f - THERMAL_STEP, thermal_manager_get_cap());
}

void test_throttle_holds_in_band(void)
{
    thermal_manager_set_mock_temp(61.0f);
    thermal_poll_step();
    float throttled_cap = thermal_manager_get_cap();

    /* Temp 59 is inside [58, 60] band */
    thermal_manager_set_mock_temp(59.0f);
    thermal_poll_step();
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, throttled_cap, thermal_manager_get_cap());
}

void test_throttle_respects_min_cap_floor(void)
{
    thermal_manager_set_mock_temp(65.0f);
    for (int i = 0; i < 120; i++) {
        thermal_poll_step();
    }
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, THERMAL_MIN_CAP, thermal_manager_get_cap());
    TEST_ASSERT_EQUAL_UINT8(10, thermal_manager_get_cap_pct());
}

void test_emergency_sets_cap_zero(void)
{
    thermal_manager_set_mock_temp(81.0f);
    /* BUG-221: first extreme poll is held by thermal_guard_step */
    thermal_poll_step();
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, 1.0f, thermal_manager_get_cap());

    /* Second consecutive poll confirms emergency shutdown -> cap = 0.0 */
    thermal_poll_step();
    TEST_ASSERT_EQUAL_FLOAT(0.0f, thermal_manager_get_cap());
    TEST_ASSERT_EQUAL_UINT8(0, thermal_manager_get_cap_pct());
    TEST_ASSERT_TRUE(thermal_manager_is_throttling());
}

/* =========================================================================
 * BUG-58: Fault Detection (via real thermal_manager.c)
 * ========================================================================= */

void test_fault_low_threshold(void)
{
    TEST_ASSERT_EQUAL_INT(50, THERMAL_FAULT_LOW_MV);
}

void test_fault_high_threshold(void)
{
    TEST_ASSERT_EQUAL_INT(3250, THERMAL_FAULT_HIGH_MV);
}

void test_fault_caps_at_75_percent(void)
{
    /* Shorted (< 50 mV): held on 1st poll, confirmed on 2nd poll */
    thermal_manager_set_mock_adc_mv(40);
    thermal_poll_step();
    TEST_ASSERT_FALSE(thermal_manager_is_faulted());
    thermal_poll_step();
    TEST_ASSERT_TRUE(thermal_manager_is_faulted());
    TEST_ASSERT_EQUAL_FLOAT(0.75f, thermal_manager_get_cap());
    TEST_ASSERT_EQUAL_UINT8(75, thermal_manager_get_cap_pct());

    /* Subsequent faulted polls must NOT creep above 75% (CW-46/ZB-54) */
    thermal_poll_step();
    TEST_ASSERT_EQUAL_FLOAT(0.75f, thermal_manager_get_cap());

    /* Normal reading clears fault */
    thermal_manager_set_mock_adc_mv(1650);
    thermal_poll_step();
    TEST_ASSERT_FALSE(thermal_manager_is_faulted());

    /* Open (> 3250 mV): held on 1st poll, confirmed on 2nd poll */
    thermal_manager_set_mock_adc_mv(3300);
    thermal_poll_step();
    thermal_poll_step();
    TEST_ASSERT_TRUE(thermal_manager_is_faulted());
    TEST_ASSERT_EQUAL_FLOAT(0.75f, thermal_manager_get_cap());
}

/* =========================================================================
 * Runtime profile/threshold setters, NVS config, and NVS log rotation
 * ========================================================================= */

void test_set_profile_and_custom_threshold(void)
{
    thermal_manager_set_profile(true);
    TEST_ASSERT_TRUE(thermal_manager_is_high_temp_profile());
    TEST_ASSERT_EQUAL_FLOAT(THERMAL_TARGET_HI, s_target_temp);

    thermal_manager_set_custom_threshold(65.0f);
    TEST_ASSERT_EQUAL_FLOAT(65.0f, s_target_temp);

    /* Out-of-range custom thresholds (<40 or >80) are ignored */
    thermal_manager_set_custom_threshold(35.0f);
    TEST_ASSERT_EQUAL_FLOAT(65.0f, s_target_temp);
    thermal_manager_set_custom_threshold(85.0f);
    TEST_ASSERT_EQUAL_FLOAT(65.0f, s_target_temp);

    /* SH-05: accepted up to the 80°C cutoff, applied no higher than 75°C */
    thermal_manager_set_custom_threshold(78.0f);
    TEST_ASSERT_EQUAL_FLOAT(THERMAL_CUSTOM_MAX_TEMP, s_target_temp);
}

void test_init_loads_nvs_enclosure_and_custom_threshold(void)
{
    s_nvs_has_offset = true;
    s_nvs_offset_tenths = -20; /* -2.0°C */
    s_nvs_has_enclosure = true;
    strcpy(s_nvs_enclosure, "high-temp");

    TEST_ASSERT_EQUAL(ESP_OK, thermal_manager_init(false));
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -2.0f, s_offset_c);
    TEST_ASSERT_EQUAL_FLOAT(THERMAL_TARGET_HI, s_target_temp);

    /* Custom threshold mode overrides enclosure profile */
    s_nvs_has_therm_mode = true;
    s_nvs_therm_mode = 1;
    s_nvs_has_cust_thresh = true;
    s_nvs_cust_thresh = 64;
    TEST_ASSERT_EQUAL(ESP_OK, thermal_manager_init(false));
    TEST_ASSERT_EQUAL_FLOAT(64.0f, s_target_temp);
}

void test_thermal_event_log_ring_rotation(void)
{
    /* Trigger > THERMAL_LOG_MAX (20) throttle crossovers and verify the oldest
     * entries are rotated out while keeping THERMAL_LOG_MAX entries. */
    for (int cycle = 0; cycle < THERMAL_LOG_MAX + 3; cycle++) {
        s_mock_ticks = (uint32_t)((cycle * 2 + 1) * 1000);
        thermal_manager_set_mock_temp(62.0f);
        thermal_poll_step(); /* Crosses into throttling -> logs "throttle_dn" */

        s_mock_ticks = (uint32_t)((cycle * 2 + 2) * 1000);
        thermal_manager_set_mock_temp(50.0f);
        thermal_poll_step(); /* Recovers to 100% -> logs "throttle_up" */
    }

    TEST_ASSERT_EQUAL_size_t(THERMAL_LOG_MAX * sizeof(thermal_event_t),
                             s_nvs_log_blob_len);
    const thermal_event_t *events = (const thermal_event_t *)s_nvs_log_blob;
    /* Last event should be throttle_up at timestamp (22*2 + 2) = 46s */
    TEST_ASSERT_EQUAL_STRING("throttle_up", events[THERMAL_LOG_MAX - 1].reason);
    TEST_ASSERT_EQUAL_UINT32(46, events[THERMAL_LOG_MAX - 1].timestamp_s);
    /* First event in the 20-entry window should be timestamp 27s */
    TEST_ASSERT_EQUAL_UINT32(27, events[0].timestamp_s);
}

/* =========================================================================
 * SH-07: the NTC's ADC channel is its pin's channel
 * ========================================================================= */

void test_ntc_adc_channel_matches_ntc_gpio(void)
{
    /* ESP32-C6: GPIO0-6 are ADC1_CH0-6. thermal_manager.c carries the same
     * check as a _Static_assert so a firmware build fails too. */
    TEST_ASSERT_EQUAL_INT(LAMP_GPIO_NTC_ADC, THERMAL_ADC_CHANNEL);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_pla_target_is_60c);
    RUN_TEST(test_hi_target_is_70c);
    RUN_TEST(test_hysteresis_is_2c);
    RUN_TEST(test_emergency_temp_is_80c);
    RUN_TEST(test_min_cap_is_10_percent);
    RUN_TEST(test_throttle_step_down_above_target);
    RUN_TEST(test_throttle_step_up_below_band);
    RUN_TEST(test_throttle_holds_in_band);
    RUN_TEST(test_throttle_respects_min_cap_floor);
    RUN_TEST(test_emergency_sets_cap_zero);
    RUN_TEST(test_fault_low_threshold);
    RUN_TEST(test_fault_high_threshold);
    RUN_TEST(test_fault_caps_at_75_percent);
    RUN_TEST(test_ntc_adc_channel_matches_ntc_gpio);
    RUN_TEST(test_set_profile_and_custom_threshold);
    RUN_TEST(test_init_loads_nvs_enclosure_and_custom_threshold);
    RUN_TEST(test_thermal_event_log_ring_rotation);
    return UNITY_END();
}
