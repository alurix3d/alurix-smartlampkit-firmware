// SPDX-License-Identifier: GPL-3.0-only
#pragma once

/**
 * Alurix Smart Lamp Kit — ESPHome ADC Helper
 *
 * Reads the NTC thermistor via the ESP32-C6 ADC with multi-sampling,
 * per-read calibration, and fault detection.
 *
 * BUG-223: the sampling mirrors firmware/shared/src/thermal_manager.c after
 * BUG-221 — the poll's samples are combined by MEDIAN
 * (thermal_filter_median_mv(), the shared pure-C module compiled into this
 * build via the YAML `includes:` list), not by mean. A burst of ~0-raw
 * samples that averaged into a fake in-window ~86 mV (reported as 137 °C) or
 * an all-zero average (a spurious thermistor fault) can no longer move a
 * poll's result unless it is the majority — and a majority-corrupt poll
 * lands out-of-window, where the YAML lambda's thermal_guard_step() holds it
 * until a second consecutive poll confirms it. The sample count and the
 * fault window come from thermal_manager.h, so the two paths cannot drift.
 *
 * Requires: esp_adc (provided by CMakeLists.txt in this directory)
 */

#include "esp_log.h"
#include <math.h>
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"

#include "thermal_manager.h"   // THERMAL_ADC_CHANNEL, THERMAL_SAMPLES, THERMAL_FAULT_LOW_MV/HIGH_MV
#include "thermal_filter.h"    // thermal_filter_median_mv()
#include "lamp_thermal_mock.h" // lamp_test_apply_adc_glitch() — identity in production

static bool adc_initialized = false;
static adc_oneshot_unit_handle_t adc1_handle;
static adc_cali_handle_t adc1_cali_handle;
static bool do_calibration = false;

/* BUG-351 parity: the median mV of the last poll, so the thermistor-fault
 * event-log line can carry the value that separates an open thermistor from
 * a short from a marginal joint — the same number the shared path logs. */
static int adc_last_median_mv = 0;

inline void init_c6_adc() {
    if (adc_initialized) return;

    adc_oneshot_unit_init_cfg_t init_config = {
        .unit_id = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    if (adc_oneshot_new_unit(&init_config, &adc1_handle) != ESP_OK) {
        ESP_LOGE("ADC", "Failed to init ADC unit.");
        return;
    }

    adc_oneshot_chan_cfg_t config = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_oneshot_config_channel(adc1_handle, (adc_channel_t)THERMAL_ADC_CHANNEL, &config) != ESP_OK) {
        ESP_LOGE("ADC", "Failed to config ADC channel.");
        return;
    }

    // Calibration scheme for C6
    adc_cali_curve_fitting_config_t cali_config = {
        .unit_id = ADC_UNIT_1,
        .chan = (adc_channel_t)THERMAL_ADC_CHANNEL,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_config, &adc1_cali_handle) == ESP_OK) {
        do_calibration = true;
    }

    adc_initialized = true;
    ESP_LOGI("ADC", "Hardware ADC initialized on GPIO3 (Channel %d).", (int)THERMAL_ADC_CHANNEL);
}

/**
 * One poll: THERMAL_SAMPLES calibrated reads, combined by median.
 *
 * @param thermistor_fault  set when the median is outside the shared
 *                          THERMAL_FAULT_LOW_MV..THERMAL_FAULT_HIGH_MV
 *                          window, or when every read failed. This is the
 *                          RAW classification — the caller confirms it
 *                          across polls before acting (BUG-223).
 * @return the median voltage in volts (0.0 when every read failed)
 */
inline float read_c6_adc_voltage_ex(bool *thermistor_fault) {
    if (!adc_initialized) init_c6_adc();
    if (!adc_initialized) {
        *thermistor_fault = true;
        return 0.0f;
    }

    /* Each raw reading is calibrated individually before combining — more
     * accurate than calibrating the combined raw value. */
    int samples_mv[THERMAL_SAMPLES];
    int valid_reads = 0;

    for (int i = 0; i < THERMAL_SAMPLES; i++) {
        int raw = 0;
        esp_err_t err = adc_oneshot_read(adc1_handle, (adc_channel_t)THERMAL_ADC_CHANNEL, &raw);
        if (err != ESP_OK) {
            ESP_LOGW("ADC", "Read %d failed (err=%d), skipping", i, err);
            continue;
        }

        int voltage_mv = 0;
        if (do_calibration) {
            adc_cali_raw_to_voltage(adc1_cali_handle, raw, &voltage_mv);
        } else {
            voltage_mv = raw * 3300 / 4095;
        }
        /* Test-build seam (BUG-223): the bench can zero the first N samples
         * of a poll to replay the BUG-221 glitch burst at the sample level.
         * Identity in production. */
        samples_mv[valid_reads++] = lamp_test_apply_adc_glitch(i, voltage_mv);
    }
    lamp_test_adc_poll_done();

    /* If no valid reads at all, report fault */
    if (valid_reads == 0) {
        ESP_LOGE("ADC", "All %d ADC reads failed — thermistor fault", THERMAL_SAMPLES);
        adc_last_median_mv = 0;
        *thermistor_fault = true;
        return 0.0f;
    }

    int med_mv = thermal_filter_median_mv(samples_mv, valid_reads);
    adc_last_median_mv = med_mv;
    *thermistor_fault = (med_mv < THERMAL_FAULT_LOW_MV || med_mv > THERMAL_FAULT_HIGH_MV);
    return med_mv / 1000.0f;
}
