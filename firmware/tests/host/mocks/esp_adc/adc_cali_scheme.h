// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "esp_err.h"
#include "esp_adc/adc_cali.h"

typedef struct {
    int unit_id;
    int chan;
    int atten;
    int bitwidth;
} adc_cali_curve_fitting_config_t;

static esp_err_t g_mock_adc_cali_err = ESP_OK;

static inline esp_err_t adc_cali_create_scheme_curve_fitting(
    const adc_cali_curve_fitting_config_t *cfg,
    adc_cali_handle_t *ret_handle)
{
    (void)cfg;
    if (g_mock_adc_cali_err != ESP_OK) return g_mock_adc_cali_err;
    if (ret_handle) *ret_handle = (adc_cali_handle_t)0xCA11;
    return ESP_OK;
}
