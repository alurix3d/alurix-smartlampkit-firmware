// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — ESPHome/Shared Thermal Constants Consistency Test (BUG-96)
 *
 * Parses the actual ESPHome configuration and helper files at test runtime:
 *   - firmware/esphome/alurix-smart-lamp-kit.yaml
 *   - firmware/esphome/lamp_nvs_helper.h
 *   - firmware/shared/Kconfig
 * and compiles the real firmware/esphome/lamp_adc_helper.h directly against
 * thermal_manager.h and thermal_filter.h so any divergence between ESPHome and
 * the shared C library fails CI immediately.
 *
 * REQ §6.1: Thermal management must activate at 60°C (PLA) / 70°C (high-temp).
 */

#include "unity.h"
#include "thermal_manager.h"
#include "thermal_filter.h"
#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* lamp_adc_helper.h and lamp_thermal_mock.h are written for ESPHome's C++
 * build, where a plain `inline` function in a header is an ordinary
 * definition. In C99 and later the same text alone is only an "inline
 * definition": it emits no symbol and may not touch the helpers' static
 * state. Declaring each function extern first makes this translation unit
 * the one that emits it, so the real helpers compile unchanged under clang
 * and gcc. (Redefining `inline` as `static inline` instead breaks on gcc: the
 * esp_adc mocks already say `static inline`, giving a duplicate `static`.) */
extern void  init_c6_adc(void);
extern float read_c6_adc_voltage_ex(bool *thermistor_fault);
extern void  lamp_test_set_mock_temp(float temp_c);
extern void  lamp_test_clear_mock_temp(void);
extern float lamp_test_apply_mock_temp(float measured_c);
extern void  lamp_test_inject_adc_glitch(int zero_samples, int polls);
extern int   lamp_test_apply_adc_glitch(int sample_index, int measured_mv);
extern void  lamp_test_adc_poll_done(void);

#define SMARTLAMP_TEST_API 1
/* clang's -Wstatic-in-inline does not take the extern declarations above into
 * account and would flag every use of the helpers' statics; gcc does. */
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wstatic-in-inline"
#endif
#include "lamp_adc_helper.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

#ifndef SOURCE_FIRMWARE_DIR
#define SOURCE_FIRMWARE_DIR "../.."
#endif

static FILE *open_fw_file(const char *rel_path)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", SOURCE_FIRMWARE_DIR, rel_path);
    FILE *f = fopen(path, "r");
    if (f) return f;

    snprintf(path, sizeof(path), "../../%s", rel_path);
    f = fopen(path, "r");
    if (f) return f;

    snprintf(path, sizeof(path), "../firmware/%s", rel_path);
    return fopen(path, "r");
}

static size_t read_fw_file(const char *rel_path, char *buf, size_t cap)
{
    FILE *f = open_fw_file(rel_path);
    TEST_ASSERT_NOT_NULL_MESSAGE(f, rel_path);
    size_t n = fread(buf, 1, cap - 1, f);
    buf[n] = '\0';
    int more = fgetc(f);
    fclose(f);
    /* A silently truncated file would make every later strstr() miss and
     * read as a parse failure somewhere unrelated. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(EOF, more, "file larger than its test buffer");
    return n;
}

/* Parse a float or known shared macro token after `needle` */
static float parse_value_or_macro(const char *text, const char *needle)
{
    const char *p = strstr(text, needle);
    TEST_ASSERT_NOT_NULL_MESSAGE(p, needle);
    p += strlen(needle);
    while (*p == ' ' || *p == '\t' || *p == '"' || *p == '\'') p++;

    if (strncmp(p, "THERMAL_TARGET_PLA", 18) == 0) return THERMAL_TARGET_PLA;
    if (strncmp(p, "THERMAL_TARGET_HI", 17) == 0)  return THERMAL_TARGET_HI;
    if (strncmp(p, "THERMAL_EMERGENCY_TEMP", 22) == 0) return THERMAL_EMERGENCY_TEMP;

    char *end = NULL;
    float val = strtof(p, &end);
    TEST_ASSERT_TRUE_MESSAGE(end != p, needle);
    if (strncmp(end, "kOhm", 4) == 0) {
        val *= 1000.0f;
    }
    return val;
}

static char s_yaml_buf[96 * 1024];
static char s_nvs_helper_buf[16 * 1024];
static char s_kconfig_buf[8 * 1024];

void setUp(void)
{
    read_fw_file("esphome/alurix-smart-lamp-kit.yaml", s_yaml_buf, sizeof(s_yaml_buf));
    read_fw_file("esphome/lamp_nvs_helper.h", s_nvs_helper_buf, sizeof(s_nvs_helper_buf));
    read_fw_file("shared/Kconfig", s_kconfig_buf, sizeof(s_kconfig_buf));

    adc_initialized = false;
    do_calibration = false;
    adc_last_median_mv = 0;
    g_mock_adc_new_unit_err = ESP_OK;
    g_mock_adc_config_err = ESP_OK;
    g_mock_adc_read_err = ESP_OK;
    g_mock_adc_cali_err = ESP_OK;
    g_mock_adc_sample_count = 0;
    g_mock_adc_sample_idx = 0;
    g_mock_adc_default_mv = 1650;
    lamp_test_inject_adc_glitch(0, 0);
}

void tearDown(void)
{
    lamp_test_inject_adc_glitch(0, 0);
}

/* =========================================================================
 * Consistency assertions — parsed from real ESPHome YAML / C headers / Kconfig
 * ========================================================================= */

void test_esphome_series_resistor_matches_shared(void)
{
    const char *sec = strstr(s_yaml_buf, "id: temp_resistance");
    TEST_ASSERT_NOT_NULL(sec);
    float yaml_series_r = parse_value_or_macro(sec, "resistor:");
    TEST_ASSERT_FLOAT_WITHIN(1.0f, THERMAL_SERIES_R, yaml_series_r);
}

void test_esphome_ntc_beta_matches_shared(void)
{
    const char *sec = strstr(s_yaml_buf, "id: pcb_temp");
    TEST_ASSERT_NOT_NULL(sec);
    float yaml_beta = parse_value_or_macro(sec, "b_constant:");
    TEST_ASSERT_FLOAT_WITHIN(1.0f, THERMAL_NTC_BETA, yaml_beta);
}

void test_esphome_ntc_ref_r_matches_shared(void)
{
    const char *sec = strstr(s_yaml_buf, "id: pcb_temp");
    TEST_ASSERT_NOT_NULL(sec);
    float yaml_ref_r = parse_value_or_macro(sec, "reference_resistance:");
    TEST_ASSERT_FLOAT_WITHIN(1.0f, THERMAL_NTC_REF_R, yaml_ref_r);
}

void test_esphome_vcc_matches_shared(void)
{
    const char *sec = strstr(s_yaml_buf, "id: temp_resistance");
    TEST_ASSERT_NOT_NULL(sec);
    float yaml_vcc = parse_value_or_macro(sec, "reference_voltage:");
    TEST_ASSERT_FLOAT_WITHIN(0.01f, THERMAL_VCC, yaml_vcc);
}

void test_esphome_pla_target_matches_shared(void)
{
    /* Verify both YAML enclosure_profile PLA branch and lamp_nvs_helper.h default */
    const char *yaml_pla = strstr(s_yaml_buf, "if (x == \"PLA\")");
    TEST_ASSERT_NOT_NULL(yaml_pla);
    float yaml_pla_target = parse_value_or_macro(yaml_pla, "id(max_temp_threshold) =");
    TEST_ASSERT_FLOAT_WITHIN(0.5f, THERMAL_TARGET_PLA, yaml_pla_target);

    const char *fn = strstr(s_nvs_helper_buf, "read_nvs_enclosure_temp");
    TEST_ASSERT_NOT_NULL(fn);
    float helper_pla_target = parse_value_or_macro(fn, "int max_temp =");
    TEST_ASSERT_FLOAT_WITHIN(0.5f, THERMAL_TARGET_PLA, helper_pla_target);
}

void test_esphome_ht_target_matches_shared(void)
{
    /* Verify both YAML enclosure_profile else branch and lamp_nvs_helper.h high-temp branch */
    const char *yaml_pla = strstr(s_yaml_buf, "if (x == \"PLA\")");
    TEST_ASSERT_NOT_NULL(yaml_pla);
    const char *yaml_else = strstr(yaml_pla, "} else {");
    TEST_ASSERT_NOT_NULL(yaml_else);
    float yaml_ht_target = parse_value_or_macro(yaml_else, "id(max_temp_threshold) =");
    TEST_ASSERT_FLOAT_WITHIN(0.5f, THERMAL_TARGET_HI, yaml_ht_target);

    const char *fn = strstr(s_nvs_helper_buf, "read_nvs_enclosure_temp");
    TEST_ASSERT_NOT_NULL(fn);
    const char *ht_branch = strstr(fn, "\"high-temp\"");
    TEST_ASSERT_NOT_NULL(ht_branch);
    float helper_ht_target = parse_value_or_macro(ht_branch, "max_temp =");
    TEST_ASSERT_FLOAT_WITHIN(0.5f, THERMAL_TARGET_HI, helper_ht_target);
}

void test_esphome_emergency_temp_matches_shared(void)
{
    /* Verify the YAML's thermal_guard_step() call passes THERMAL_EMERGENCY_TEMP
     * as its threshold. Anchored on the call itself, `thermal_guard_step(`
     * followed by `&guard`, so the comment naming `thermal_guard_step()` does
     * not match, and judged on the call's own last argument (between its last
     * comma and the `)` before its `;`), so the ESP_LOGE that also prints
     * THERMAL_EMERGENCY_TEMP further down cannot supply it. Whitespace and
     * newlines between the arguments are allowed. */
    static const char call[] = "thermal_guard_step(";
    int calls = 0;
    for (const char *p = strstr(s_yaml_buf, call); p; p = strstr(p + 1, call)) {
        const char *args = p + strlen(call);
        while (isspace((unsigned char)*args)) args++;
        if (strncmp(args, "&guard", 6) != 0) continue;
        calls++;

        const char *semi = strchr(args, ';');
        TEST_ASSERT_NOT_NULL_MESSAGE(semi, "thermal_guard_step(&guard, ...) has no closing ';'");
        const char *close = semi;
        while (close > args && *close != ')') close--;
        TEST_ASSERT_TRUE_MESSAGE(*close == ')', "thermal_guard_step(&guard, ...) has no closing ')'");
        const char *last = close;
        while (last > args && *last != ',') last--;
        TEST_ASSERT_TRUE_MESSAGE(*last == ',', "thermal_guard_step(&guard, ...) has a single argument");

        last++;
        while (last < close && isspace((unsigned char)*last)) last++;
        const char *end = close;
        while (end > last && isspace((unsigned char)end[-1])) end--;
        static const char want[] = "THERMAL_EMERGENCY_TEMP";
        TEST_ASSERT_TRUE_MESSAGE(
            (size_t)(end - last) == strlen(want) && strncmp(last, want, strlen(want)) == 0,
            "ESPHome YAML must pass THERMAL_EMERGENCY_TEMP as thermal_guard_step()'s threshold");
    }
    TEST_ASSERT_TRUE_MESSAGE(calls > 0,
        "thermal_guard_step(&guard, ...) call not found in the ESPHome YAML");
}

void test_esphome_default_offset_matches_kconfig(void)
{
    /* Parse Kconfig default for SMARTLAMP_THERMAL_OFFSET and compare with lamp_nvs_helper.h */
    const char *kcfg = strstr(s_kconfig_buf, "config SMARTLAMP_THERMAL_OFFSET");
    TEST_ASSERT_NOT_NULL(kcfg);
    float kconfig_default = parse_value_or_macro(kcfg, "default");

    const char *fn = strstr(s_nvs_helper_buf, "read_nvs_thermal_offset");
    TEST_ASSERT_NOT_NULL(fn);
    float esphome_default = parse_value_or_macro(fn, "float offset =");

    TEST_ASSERT_FLOAT_WITHIN(0.01f, kconfig_default, esphome_default);
}

void test_esphome_pla_below_ht_target(void)
{
    const char *fn = strstr(s_nvs_helper_buf, "read_nvs_enclosure_temp");
    TEST_ASSERT_NOT_NULL(fn);
    float pla_target = parse_value_or_macro(fn, "int max_temp =");
    const char *ht_branch = strstr(fn, "\"high-temp\"");
    TEST_ASSERT_NOT_NULL(ht_branch);
    float ht_target = parse_value_or_macro(ht_branch, "max_temp =");
    TEST_ASSERT_LESS_THAN_FLOAT(ht_target, pla_target);
}

void test_esphome_ht_target_below_emergency(void)
{
    const char *fn = strstr(s_nvs_helper_buf, "read_nvs_enclosure_temp");
    TEST_ASSERT_NOT_NULL(fn);
    const char *ht_branch = strstr(fn, "\"high-temp\"");
    TEST_ASSERT_NOT_NULL(ht_branch);
    float ht_target = parse_value_or_macro(ht_branch, "max_temp =");
    TEST_ASSERT_LESS_THAN_FLOAT(THERMAL_EMERGENCY_TEMP, ht_target);
}

void test_esphome_confirm_polls_match_shared_guard(void)
{
    /* Verify thermal_guard_step requires THERMAL_GUARD_CONFIRM_POLLS (2) polls */
    thermal_guard_t guard = {0};
    TEST_ASSERT_EQUAL_INT(2, THERMAL_GUARD_CONFIRM_POLLS);
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_HOLD,
                      thermal_guard_step(&guard, true, 0.0f, THERMAL_EMERGENCY_TEMP));
    TEST_ASSERT_EQUAL(THERMAL_VERDICT_FAULT,
                      thermal_guard_step(&guard, true, 0.0f, THERMAL_EMERGENCY_TEMP));
}

void test_esphome_sample_count_tolerates_the_bug221_burst(void)
{
    /* Execute the real read_c6_adc_voltage_ex() from firmware/esphome/lamp_adc_helper.h
     * with lamp_test_inject_adc_glitch() to verify 6/12 corrupt samples are ignored
     * by the median while 12/12 corrupt samples flag a thermistor fault. */
    g_mock_adc_default_mv = 1500;
    lamp_test_inject_adc_glitch(THERMAL_SAMPLES / 2, 1);

    bool fault = false;
    float v = read_c6_adc_voltage_ex(&fault);
    TEST_ASSERT_FALSE(fault);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 1.500f, v);
    TEST_ASSERT_EQUAL_INT(1500, adc_last_median_mv);

    /* 12 of 12 corrupt lands out-of-window (< THERMAL_FAULT_LOW_MV) -> fault=true */
    lamp_test_inject_adc_glitch(THERMAL_SAMPLES, 1);
    v = read_c6_adc_voltage_ex(&fault);
    TEST_ASSERT_TRUE(fault);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.0f, v);
    TEST_ASSERT_LESS_THAN_INT(THERMAL_FAULT_LOW_MV, adc_last_median_mv);
}

/* The YAML's own copy of the micro-throttle (the lambda on pcb_temp). These
 * are literals there, so each must equal the shared constant it mirrors. */
static const char *yaml_throttle_section(void)
{
    const char *sec = strstr(s_yaml_buf, "--- Continuous micro-adjustment");
    TEST_ASSERT_NOT_NULL_MESSAGE(sec, "YAML micro-throttle block not found");
    return sec;
}

void test_esphome_hysteresis_matches_shared(void)
{
    float yaml_hyst = parse_value_or_macro(yaml_throttle_section(), "float hysteresis =");
    TEST_ASSERT_FLOAT_WITHIN(0.001f, THERMAL_HYSTERESIS, yaml_hyst);
}

void test_esphome_throttle_step_matches_shared(void)
{
    const char *sec = yaml_throttle_section();
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, THERMAL_STEP, parse_value_or_macro(sec, "cap -="));
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, THERMAL_STEP, parse_value_or_macro(sec, "cap +="));
}

void test_esphome_min_cap_matches_shared(void)
{
    float yaml_min = parse_value_or_macro(yaml_throttle_section(), "if (cap <");
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, THERMAL_MIN_CAP, yaml_min);
}

void test_esphome_fault_cap_is_75_percent(void)
{
    /* REQ §4.2 / BUG-58: a confirmed thermistor fault caps at 75%, the value
     * thermal_manager.c applies (test_thermal_profiles runs that path). */
    const char *fault = strstr(s_yaml_buf, "if (verdict == THERMAL_VERDICT_FAULT)");
    TEST_ASSERT_NOT_NULL(fault);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, 0.75f,
        parse_value_or_macro(fault, "id(thermal_brightness_cap) ="));
}

void test_esphome_globals_initial_values_match_shared(void)
{
    /* The globals hold these values from boot until on_boot reads NVS. */
    const char *thr = strstr(s_yaml_buf, "- id: max_temp_threshold");
    TEST_ASSERT_NOT_NULL(thr);
    TEST_ASSERT_FLOAT_WITHIN(0.5f, THERMAL_TARGET_PLA,
        parse_value_or_macro(thr, "initial_value:"));

    const char *kcfg = strstr(s_kconfig_buf, "config SMARTLAMP_THERMAL_OFFSET");
    TEST_ASSERT_NOT_NULL(kcfg);
    const char *off = strstr(s_yaml_buf, "- id: hardware_temp_offset");
    TEST_ASSERT_NOT_NULL(off);
    TEST_ASSERT_FLOAT_WITHIN(0.01f, parse_value_or_macro(kcfg, "default"),
        parse_value_or_macro(off, "initial_value:"));
}

int main(void)
{
    UNITY_BEGIN();

    /* Hardware constants */
    RUN_TEST(test_esphome_series_resistor_matches_shared);
    RUN_TEST(test_esphome_ntc_beta_matches_shared);
    RUN_TEST(test_esphome_ntc_ref_r_matches_shared);
    RUN_TEST(test_esphome_vcc_matches_shared);

    /* Throttle targets */
    RUN_TEST(test_esphome_pla_target_matches_shared);
    RUN_TEST(test_esphome_ht_target_matches_shared);
    RUN_TEST(test_esphome_emergency_temp_matches_shared);
    RUN_TEST(test_esphome_pla_below_ht_target);
    RUN_TEST(test_esphome_ht_target_below_emergency);
    RUN_TEST(test_esphome_hysteresis_matches_shared);
    RUN_TEST(test_esphome_throttle_step_matches_shared);
    RUN_TEST(test_esphome_min_cap_matches_shared);
    RUN_TEST(test_esphome_fault_cap_is_75_percent);
    RUN_TEST(test_esphome_globals_initial_values_match_shared);

    /* BUG-223 glitch guard & real lamp_adc_helper.h execution */
    RUN_TEST(test_esphome_confirm_polls_match_shared_guard);
    RUN_TEST(test_esphome_sample_count_tolerates_the_bug221_burst);

    /* Calibration offset */
    RUN_TEST(test_esphome_default_offset_matches_kconfig);

    return UNITY_END();
}
