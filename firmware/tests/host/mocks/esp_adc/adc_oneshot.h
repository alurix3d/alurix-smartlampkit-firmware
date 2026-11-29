// SPDX-License-Identifier: GPL-3.0-only
#pragma once

/* hal/adc_types.h: the channel id the real driver takes (lamp_adc_helper.h casts
 * THERMAL_ADC_CHANNEL to it, EH-13). */
typedef int adc_channel_t;
#include "esp_err.h"

typedef void *adc_oneshot_unit_handle_t;

#define ADC_UNIT_1          0
#define ADC_ULP_MODE_DISABLE 0
#define ADC_ATTEN_DB_12     3
#define ADC_BITWIDTH_DEFAULT 0
#define ADC_CHANNEL_2       2
#define ADC_CHANNEL_3       3

typedef struct {
    int unit_id;
    int ulp_mode;
} adc_oneshot_unit_init_cfg_t;

typedef struct {
    int atten;
    int bitwidth;
} adc_oneshot_chan_cfg_t;

static esp_err_t g_mock_adc_new_unit_err = ESP_OK;
static esp_err_t g_mock_adc_config_err   = ESP_OK;
static esp_err_t g_mock_adc_read_err     = ESP_OK;
static int       g_mock_adc_samples_mv[32];
static int       g_mock_adc_sample_count = 0;
static int       g_mock_adc_sample_idx   = 0;
static int       g_mock_adc_default_mv   = 1650;

static inline esp_err_t adc_oneshot_new_unit(const adc_oneshot_unit_init_cfg_t *cfg,
                                             adc_oneshot_unit_handle_t *out_handle)
{
    (void)cfg;
    if (g_mock_adc_new_unit_err != ESP_OK) return g_mock_adc_new_unit_err;
    if (out_handle) *out_handle = (adc_oneshot_unit_handle_t)0xADC1;
    return ESP_OK;
}

static inline esp_err_t adc_oneshot_config_channel(adc_oneshot_unit_handle_t handle,
                                                   int chan,
                                                   const adc_oneshot_chan_cfg_t *cfg)
{
    (void)handle; (void)chan; (void)cfg;
    return g_mock_adc_config_err;
}

static inline esp_err_t adc_oneshot_read(adc_oneshot_unit_handle_t handle,
                                         int chan, int *out_raw)
{
    (void)handle; (void)chan;
    if (g_mock_adc_read_err != ESP_OK) return g_mock_adc_read_err;
    int mv = g_mock_adc_default_mv;
    if (g_mock_adc_sample_idx < g_mock_adc_sample_count) {
        mv = g_mock_adc_samples_mv[g_mock_adc_sample_idx++];
    }
    if (out_raw) *out_raw = mv;
    return ESP_OK;
}
