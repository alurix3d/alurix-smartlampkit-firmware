// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Thermal Calculation Unit Tests
 *
 * Tests the real Steinhart-Hart beta equation conversion (mv_to_celsius in
 * thermal_manager.c) and throttle threshold boundary cases.
 *
 * REQ §6.1: Thermal management must activate at 60°C (PLA) / 70°C (high-temp).
 */

#include "unity.h"
#include <math.h>
#include <stdint.h>
#include <stdbool.h>

typedef void *TaskHandle_t;
typedef int   BaseType_t;
#define pdPASS 1
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) (ms)
#define configTICK_RATE_HZ 1000

static BaseType_t xTaskCreate(void *fn, const char *name, int stack,
                              void *param, int prio, TaskHandle_t *handle)
{
    (void)fn; (void)name; (void)stack; (void)param; (void)prio; (void)handle;
    return pdPASS;
}
static void vTaskDelay(uint32_t ticks) { (void)ticks; }
static uint32_t xTaskGetTickCount(void) { return 0; }

void event_log_write(const char *tag, const char *fmt, ...)
{
    (void)tag; (void)fmt;
}

#include "nvs.h"
esp_err_t nvs_get_i8(nvs_handle_t h, const char *k, int8_t *v)
{
    (void)h; (void)k; (void)v;
    return ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v)
{
    (void)h; (void)k; (void)v;
    return ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *l)
{
    (void)h; (void)k; (void)v; (void)l;
    return ESP_ERR_NVS_NOT_FOUND;
}

#include "thermal_manager.c"

void setUp(void)
{
    s_offset_c = 0.0f;
}

void tearDown(void) {}

/* =========================================================================
 * Reference point: NTC at 25°C → V_ntc ≈ Vcc/2 = 1650 mV
 * (when R_ntc = R_series = 10kΩ, equal voltage divider)
 * ========================================================================= */

void test_thermal_25c_reference_point(void)
{
    /* At 25°C, R_ntc = R_ref = 10kΩ, voltage divider gives Vcc/2 */
    int mv_at_25c = (int)(THERMAL_VCC * 1000.0f * THERMAL_NTC_REF_R /
                          (THERMAL_NTC_REF_R + THERMAL_SERIES_R));
    s_offset_c = 0.0f;
    float temp = mv_to_celsius(mv_at_25c);
    /* Should be very close to 25°C (within 0.5°C of rounding) */
    TEST_ASSERT_FLOAT_WITHIN(0.5f, 25.0f, temp);
}

/* =========================================================================
 * The real conversion against an independent oracle: the beta equation
 * written out from its definition with the published thermal_manager.h
 * constants. Before SH-21 this oracle was all the suite tested; it now
 * checks mv_to_celsius() itself across the whole in-window range.
 * ========================================================================= */

static float beta_equation_celsius(int mv)
{
    float v_ntc = (float)mv / 1000.0f;
    float r_ntc = THERMAL_SERIES_R * v_ntc / (THERMAL_VCC - v_ntc);
    float temp_k = 1.0f / ((1.0f / 298.15f) +
                           (1.0f / THERMAL_NTC_BETA) * logf(r_ntc / THERMAL_NTC_REF_R));
    return temp_k - 273.15f;
}

void test_thermal_mv_to_celsius_matches_beta_equation(void)
{
    s_offset_c = 0.0f;
    for (int mv = THERMAL_FAULT_LOW_MV + 1; mv < THERMAL_FAULT_HIGH_MV; mv += 25) {
        TEST_ASSERT_FLOAT_WITHIN(0.05f, beta_equation_celsius(mv), mv_to_celsius(mv));
    }
}

/* =========================================================================
 * Monotonicity: higher mV → cooler temperature (NTC in lower leg)
 * With NTC as the lower resistor:
 *   - Cold (high R_ntc) → higher V_ntc → higher mV
 *   - Hot (low R_ntc) → lower V_ntc → lower mV
 * ========================================================================= */

void test_thermal_monotonicity(void)
{
    s_offset_c = 0.0f;
    float temp_low_mv  = mv_to_celsius(500);   /* Hot */
    float temp_mid_mv  = mv_to_celsius(1650);  /* ~25°C */
    float temp_high_mv = mv_to_celsius(2800);  /* Cold */

    TEST_ASSERT_GREATER_THAN_FLOAT(temp_mid_mv, temp_low_mv);
    TEST_ASSERT_GREATER_THAN_FLOAT(temp_high_mv, temp_mid_mv);
}

/* =========================================================================
 * Calibration offset: shifts result by the specified delta
 * ========================================================================= */

void test_thermal_calibration_offset(void)
{
    s_offset_c = 0.0f;
    float base = mv_to_celsius(1650);

    /* thermal_manager_init loads CONFIG_SMARTLAMP_THERMAL_OFFSET (-1.38f) */
    TEST_ASSERT_EQUAL(ESP_OK, thermal_manager_init(false));
    float with_offset = mv_to_celsius(1650);  /* Rev-B calibration offset (BUG-96) */
    TEST_ASSERT_FLOAT_WITHIN(0.01f, -1.38f, with_offset - base);
}

/* =========================================================================
 * Throttle threshold constants are sane
 * ========================================================================= */

void test_thermal_pla_threshold_below_emergency(void)
{
    TEST_ASSERT_LESS_THAN_FLOAT(THERMAL_EMERGENCY_TEMP, THERMAL_TARGET_PLA);
}

void test_thermal_hitemp_threshold_below_emergency(void)
{
    TEST_ASSERT_LESS_THAN_FLOAT(THERMAL_EMERGENCY_TEMP, THERMAL_TARGET_HI);
}

void test_thermal_pla_below_hitemp(void)
{
    TEST_ASSERT_LESS_THAN_FLOAT(THERMAL_TARGET_HI, THERMAL_TARGET_PLA);
}

void test_thermal_hysteresis_positive(void)
{
    TEST_ASSERT_GREATER_THAN_FLOAT(0.0f, THERMAL_HYSTERESIS);
}

void test_thermal_min_cap_above_zero(void)
{
    TEST_ASSERT_GREATER_THAN_FLOAT(0.0f, THERMAL_MIN_CAP);
    TEST_ASSERT_LESS_THAN_FLOAT(1.0f, THERMAL_MIN_CAP);
}

void test_thermal_step_positive_and_small(void)
{
    TEST_ASSERT_GREATER_THAN_FLOAT(0.0f, THERMAL_STEP);
    TEST_ASSERT_LESS_OR_EQUAL_FLOAT(0.05f, THERMAL_STEP);
}

/* =========================================================================
 * Fault detection thresholds are ordered correctly
 * ========================================================================= */

void test_thermal_fault_thresholds_ordered(void)
{
    TEST_ASSERT_LESS_THAN(THERMAL_FAULT_HIGH_MV, THERMAL_FAULT_LOW_MV);
    TEST_ASSERT_GREATER_THAN(0, THERMAL_FAULT_LOW_MV);
    TEST_ASSERT_LESS_THAN((int)(THERMAL_VCC * 1000), THERMAL_FAULT_HIGH_MV);
}

/* =========================================================================
 * Extreme ADC values: should not produce NaN or Inf
 * ========================================================================= */

void test_thermal_low_mv_no_nan(void)
{
    s_offset_c = 0.0f;
    float temp = mv_to_celsius(THERMAL_FAULT_LOW_MV + 1);
    TEST_ASSERT_FALSE(isnan(temp));
    TEST_ASSERT_FALSE(isinf(temp));
}

void test_thermal_high_mv_no_nan(void)
{
    s_offset_c = 0.0f;
    float temp = mv_to_celsius(THERMAL_FAULT_HIGH_MV - 1);
    TEST_ASSERT_FALSE(isnan(temp));
    TEST_ASSERT_FALSE(isinf(temp));
}

/* =========================================================================
 * Main
 * ========================================================================= */

int main(void)
{
    UNITY_BEGIN();

    /* Steinhart-Hart conversion */
    RUN_TEST(test_thermal_25c_reference_point);
    RUN_TEST(test_thermal_mv_to_celsius_matches_beta_equation);
    RUN_TEST(test_thermal_monotonicity);
    RUN_TEST(test_thermal_calibration_offset);

    /* Threshold sanity */
    RUN_TEST(test_thermal_pla_threshold_below_emergency);
    RUN_TEST(test_thermal_hitemp_threshold_below_emergency);
    RUN_TEST(test_thermal_pla_below_hitemp);
    RUN_TEST(test_thermal_hysteresis_positive);
    RUN_TEST(test_thermal_min_cap_above_zero);
    RUN_TEST(test_thermal_step_positive_and_small);

    /* Fault detection */
    RUN_TEST(test_thermal_fault_thresholds_ordered);
    RUN_TEST(test_thermal_low_mv_no_nan);
    RUN_TEST(test_thermal_high_mv_no_nan);

    return UNITY_END();
}
