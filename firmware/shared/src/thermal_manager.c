// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Thermal Manager Implementation
 *
 * Reads NTC thermistor via ESP-IDF ADC oneshot API with curve-fitting
 * calibration, applies the Steinhart-Hart beta equation, and runs a
 * continuous micro-throttling algorithm on a background FreeRTOS task.
 *
 * The thermal cap is intentionally kept SEPARATE from the effects engine
 * state — it is applied at render time inside effects_engine.c via
 * thermal_manager_get_cap(), not by writing back to s_state.brightness.
 * This guarantees the user-visible brightness is unchanged.
 */

#include "thermal_manager.h"
#include "thermal_filter.h"
#include "lamp_gpio.h"
#include "lamp_nvs.h"
#include "event_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nvs.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "lamp_err_str.h"

/* SH-07: the NTC's pin and its ADC channel are one fact written twice. On
 * the ESP32-C6, GPIO0-6 are ADC1_CH0-6, so the channel is the pin number;
 * moving either constant without the other stops the build here. */
_Static_assert(THERMAL_ADC_CHANNEL == LAMP_GPIO_NTC_ADC,
               "THERMAL_ADC_CHANNEL must be the ADC1 channel of LAMP_GPIO_NTC_ADC");

static const char *TAG = "thermal";

/* =========================================================================
 * Thermal event log (stored in NVS)
 * ========================================================================= */

#define THERMAL_LOG_MAX     20

typedef struct {
    uint32_t timestamp_s;   /**< Seconds since boot */
    float    temp_c;        /**< PCB temperature at event */
    uint8_t  cap_pct;       /**< Render cap at event (0–100) */
    char     reason[16];    /**< "throttle_dn", "throttle_up", "emerg_off" */
} thermal_event_t;

/* =========================================================================
 * Module state (all access serialised by the background task)
 * ========================================================================= */

static adc_oneshot_unit_handle_t s_adc_handle   = NULL;
static adc_cali_handle_t         s_cali_handle  = NULL;

static volatile float   s_temp_c        = 0.0f;
static float            s_cap           = 1.0f;   /**< 0.0–1.0 render cap */
static volatile bool    s_faulted       = false;
static volatile bool    s_throttling    = false;
static bool             s_was_throttling = false; /**< last poll's throttling, for crossover logging */

static float            s_target_temp   = THERMAL_TARGET_PLA;
static volatile bool    s_profile_high  = false;  /**< active enclosure profile */
static thermal_guard_t  s_guard         = {0};    /**< BUG-221 glitch debounce */
#ifndef CONFIG_SMARTLAMP_THERMAL_OFFSET
#define CONFIG_SMARTLAMP_THERMAL_OFFSET "-1.38"
#endif
static float            s_offset_c      = -1.38f;  /**< Hardware calibration offset */

#if CONFIG_SMARTLAMP_TEST_API
static volatile float   s_mock_temp     = 0.0f;
static volatile bool    s_mock_active   = false;
static volatile int     s_mock_adc_mv   = -1;   /**< <0 = inactive (BUG-123) */
#endif

/* =========================================================================
 * ADC helpers
 * ========================================================================= */

/** Read THERMAL_SAMPLES ADC readings and combine by MEDIAN. Sets *fault on error.
 *
 *  Median, not mean (BUG-221): a transient burst of ~0-raw samples returned
 *  with ESP_OK used to average into either an in-window ~86 mV — converted to
 *  a fake ~137°C that could trip the 80°C emergency — or an all-zero average
 *  classified as a thermistor fault. The median ignores a minority of corrupt
 *  samples entirely; a majority-corrupt poll lands out-of-window, where the
 *  guard in thermal_task debounces it. */
static int read_ntc_mv(bool *fault)
{
#if CONFIG_SMARTLAMP_TEST_API
    /* Injected millivolts run through the SAME fault classification the real
     * divider output does — set_mock_temp cannot exercise the fault path
     * because it bypasses the ADC entirely (BUG-123). */
    int mock_mv = s_mock_adc_mv;
    if (mock_mv >= 0) {
        if (fault) {
            *fault = (mock_mv < THERMAL_FAULT_LOW_MV ||
                      mock_mv > THERMAL_FAULT_HIGH_MV);
        }
        return mock_mv;
    }
#endif
    int samples[THERMAL_SAMPLES];
    int valid = 0;

    for (int i = 0; i < THERMAL_SAMPLES; i++) {
        int raw = 0;
        if (adc_oneshot_read(s_adc_handle, THERMAL_ADC_CHANNEL, &raw) == ESP_OK) {
            int mv = 0;
            if (s_cali_handle) {
                adc_cali_raw_to_voltage(s_cali_handle, raw, &mv);
            } else {
                mv = (int)((raw * 3300.0f) / 4095.0f);
            }
            samples[valid++] = mv;
        }
    }

    if (valid == 0) {
        if (fault) *fault = true;
        return 0;
    }

    int med_mv = thermal_filter_median_mv(samples, valid);

    if (fault) {
        *fault = (med_mv < THERMAL_FAULT_LOW_MV || med_mv > THERMAL_FAULT_HIGH_MV);
    }

    return med_mv;
}

/** Convert millivolts → °C via voltage divider and Steinhart-Hart beta equation.
 *  Also applies the hardware calibration offset stored in NVS. */
static float mv_to_celsius(int mv)
{
    /* Voltage divider: NTC is the lower resistor (DOWNSTREAM config) */
    float v_ntc  = (float)mv / 1000.0f;
    float r_ntc  = THERMAL_SERIES_R * v_ntc / (THERMAL_VCC - v_ntc);

    /* Steinhart-Hart beta equation */
    float temp_k = 1.0f / (
        (1.0f / 298.15f) +
        (1.0f / THERMAL_NTC_BETA) * logf(r_ntc / THERMAL_NTC_REF_R)
    );
    float temp_c = temp_k - 273.15f;

    /* Apply hardware calibration offset from NVS */
    temp_c += s_offset_c;

    return temp_c;
}

/* =========================================================================
 * NVS thermal event log
 * ========================================================================= */

static void append_thermal_event(float temp, uint8_t cap_pct, const char *reason)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_THERMAL, NVS_READWRITE, &h) != ESP_OK) return;

    thermal_event_t log[THERMAL_LOG_MAX] = {0};
    size_t sz = sizeof(log);
    int count = 0;

    /* Load existing log */
    if (nvs_get_blob(h, NVS_KEY_THERMAL_LOGS, log, &sz) == ESP_OK) {
        count = (int)(sz / sizeof(thermal_event_t));
    }

    /* Shift down if full (oldest entry at index 0 is dropped) */
    if (count >= THERMAL_LOG_MAX) {
        memmove(&log[0], &log[1], sizeof(thermal_event_t) * (THERMAL_LOG_MAX - 1));
        count = THERMAL_LOG_MAX - 1;
    }

    /* Append new event */
    log[count].timestamp_s = (uint32_t)(xTaskGetTickCount() / configTICK_RATE_HZ);
    log[count].temp_c      = temp;
    log[count].cap_pct     = cap_pct;
    strncpy(log[count].reason, reason, sizeof(log[count].reason) - 1);
    count++;

    nvs_set_blob(h, NVS_KEY_THERMAL_LOGS, log, count * sizeof(thermal_event_t));
    nvs_commit(h);
    nvs_close(h);

    /* Also write to persistent LittleFS event log so all firmwares get
     * thermal events in the shared cross-firmware timeline. */
    event_log_write("thermal", "%s @ %.1fC cap=%d%%", reason, temp, cap_pct);

    ESP_LOGI(TAG, "Thermal event logged: %s @ %.1f°C cap=%d%%", reason, temp, cap_pct);
}

/* =========================================================================
 * Background task
 * ========================================================================= */

/* One poll of the thermal loop. Factored out of thermal_task()'s while(1) so
 * the host tests can step the shipped algorithm one poll at a time (SH-21);
 * s_was_throttling is the loop's former local, so it lives at file scope. */
static void thermal_poll_step(void)
{
    /* --- Read (or mock) one poll --- */
    bool  fault_raw = false;
    float temp_read = 0.0f;
    int   med_mv    = 0;

#if CONFIG_SMARTLAMP_TEST_API
    if (s_mock_active) {
        /* Mock temperature feeds the SAME guard as a real reading, so
         * ZB-53's emergency injection exercises the BUG-221 debounce. */
        temp_read = s_mock_temp;
        ESP_LOGD(TAG, "[MOCK] PCB temp: %.2f°C, cap=%.0f%%",
                 temp_read, s_cap * 100.0f);
    } else
#endif
    {
        med_mv = read_ntc_mv(&fault_raw);
        if (!fault_raw) {
            temp_read = mv_to_celsius(med_mv);
        }
    }

    /* --- BUG-221 guard: act only on confirmed extremes --- */
    bool was_faulted = s_faulted;
    thermal_verdict_t verdict =
        thermal_guard_step(&s_guard, fault_raw, temp_read,
                           THERMAL_EMERGENCY_TEMP);

    if (verdict == THERMAL_VERDICT_HOLD) {
        /* Unconfirmed extreme — a lone glitchy poll (0-raw ADC burst or
         * a fake-hot conversion) changes nothing: keep the last good
         * temperature, cap and fault state as they are. A genuine
         * extreme persists and confirms on the next poll (~2 s), which
         * is negligible against minute-scale thermal ramps (REQ §4.2).
         * On develop HIL run 31724898613 a single such poll blacked the
         * lamp out (137°C from an ~86 mV glitch average). */
        ESP_LOGW(TAG, "Unconfirmed thermal extreme held (fault=%d mv=%d temp=%.1f°C) — awaiting confirmation",
                 (int)fault_raw, med_mv, temp_read);
        return;
    }

    if (verdict == THERMAL_VERDICT_FAULT) {
        s_faulted = true;
        ESP_LOGW(TAG, "Thermistor fault detected (median=%dmV) — maximum brightness is reduced", med_mv);
        if (!was_faulted) {
            /* Log once on first fault detection, not every poll */
            /* BUG-351: the median mV is what separates an open
             * thermistor from a short from a marginal joint. */
            event_log_write("thermal", "Thermistor fault detected (median=%d mV) — brightness capped at 75%%", med_mv);
        }
        s_cap = 0.75f;
        s_temp_c = 0.0f;
        /* No throttle math on a faulted read — s_temp_c is 0 here and
         * would look "cool", creeping the cap up 1%/poll past the 75%
         * fault limit. Production builds always skipped this; the
         * TEST_API variant used to fall through (cap oscillated
         * 75↔76, caught by CW-46/ZB-54). */
        return;
    }

    /* USE_TEMP or EMERGENCY: a real temperature to act on. */
    s_faulted = false;
    s_temp_c = temp_read;

    ESP_LOGD(TAG, "PCB temp: %.2f°C (median=%dmV), cap=%.0f%%",
             temp_read, med_mv, s_cap * 100.0f);

    float temp = s_temp_c;

    /* --- Emergency shutdown at 80 °C (guard-confirmed) --- */
    if (verdict == THERMAL_VERDICT_EMERGENCY) {
        ESP_LOGE(TAG, "EMERGENCY SHUTDOWN: %.1f°C > %.0f°C hard limit",
                 temp, THERMAL_EMERGENCY_TEMP);
        if (s_cap != 0.0f) {
            append_thermal_event(temp, 0, "emerg_off");
        }
        s_cap = 0.0f;
        s_throttling = true;
        return;
    }

    /* --- Continuous micro-throttle algorithm --- */
    float cap = s_cap;

    if (temp > s_target_temp) {
        /* Above target: reduce cap by 1% (imperceptible) */
        cap -= THERMAL_STEP;
        if (cap < THERMAL_MIN_CAP) cap = THERMAL_MIN_CAP;
        ESP_LOGD(TAG, "Throttle DOWN: %.1f°C > %.0f°C → cap=%.0f%%",
                 temp, s_target_temp, cap * 100.0f);
    } else if (temp < (s_target_temp - THERMAL_HYSTERESIS)) {
        /* Below hysteresis band: recover cap by 1% */
        cap += THERMAL_STEP;
        if (cap > 1.0f) cap = 1.0f;
        ESP_LOGD(TAG, "Throttle UP: %.1f°C < %.0f°C → cap=%.0f%%",
                 temp, s_target_temp - THERMAL_HYSTERESIS, cap * 100.0f);
    }
    /* else: in the [target-hysteresis, target] band → hold steady */

    s_cap = cap;
    bool now_throttling = (cap < 1.0f);
    s_throttling = now_throttling;

    /* Log exactly once on state crossover (not every poll) */
    if (now_throttling && !s_was_throttling) {
        append_thermal_event(temp, (uint8_t)(cap * 100.0f), "throttle_dn");
    } else if (!now_throttling && s_was_throttling) {
        append_thermal_event(temp, 100, "throttle_up");
    }
    s_was_throttling = now_throttling;
}

static void thermal_task(void *arg)
{
    (void)arg;
    s_was_throttling = false;

    ESP_LOGI(TAG, "Thermal manager started (target=%.0f°C, hyst=%.0f°C, poll=%dms)",
             s_target_temp, THERMAL_HYSTERESIS, THERMAL_POLL_MS);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(THERMAL_POLL_MS));
        thermal_poll_step();
    }
}

/* =========================================================================
 * Public API
 * ========================================================================= */

esp_err_t thermal_manager_init(bool high_temp_profile)
{
    s_profile_high = high_temp_profile;
    s_offset_c = (float)atof(CONFIG_SMARTLAMP_THERMAL_OFFSET);
    s_target_temp = high_temp_profile ? THERMAL_TARGET_HI : THERMAL_TARGET_PLA;

    /* --- ADC oneshot init --- */
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = ADC_UNIT_1,   /* GPIO3 → ADC1_CH3 on ESP32-C6 (LAMP_GPIO_NTC_ADC) */
    };
    esp_err_t err = adc_oneshot_new_unit(&unit_cfg, &s_adc_handle);
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGE(TAG, "Failed to init ADC unit: %s", lamp_err_str(err, eb, sizeof(eb)));
        return err;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(s_adc_handle, THERMAL_ADC_CHANNEL, &chan_cfg));

    /* --- Curve-fitting calibration (optional, degrades gracefully) --- */
    adc_cali_curve_fitting_config_t cali_cfg = {
        .unit_id  = ADC_UNIT_1,
        .chan     = THERMAL_ADC_CHANNEL,
        .atten    = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &s_cali_handle) == ESP_OK) {
        ESP_LOGI(TAG, "ADC calibration active");
    } else {
        ESP_LOGW(TAG, "ADC calibration unavailable — using raw conversion");
        s_cali_handle = NULL;
    }

    /* --- Read thermal calibration offset from NVS --- */
    nvs_handle_t h_thermal;
    if (nvs_open(NVS_NS_THERMAL, NVS_READONLY, &h_thermal) == ESP_OK) {
        int8_t offset_tenths = 0;
        if (nvs_get_i8(h_thermal, NVS_KEY_TEMP_OFFSET, &offset_tenths) == ESP_OK) {
            s_offset_c = (float)offset_tenths / 10.0f;
        }
        nvs_close(h_thermal);
    }

    /* --- Read enclosure profile / thermal mode from NVS --- */
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &h) == ESP_OK) {
        char profile[16] = {0};
        size_t sz = sizeof(profile);
        if (nvs_get_str(h, NVS_KEY_ENCLOSURE, profile, &sz) == ESP_OK) {
            if (strcmp(profile, "high-temp") == 0) {
                s_target_temp = THERMAL_TARGET_HI;
                ESP_LOGI(TAG, "Enclosure profile: high-temp (target %.0f°C)", s_target_temp);
            } else {
                s_target_temp = THERMAL_TARGET_PLA;
                ESP_LOGI(TAG, "Enclosure profile: pla (target %.0f°C)", s_target_temp);
            }
        }
        nvs_close(h);
    }

    nvs_handle_t ht;
    if (nvs_open(NVS_NS_THERMAL, NVS_READONLY, &ht) == ESP_OK) {
        uint8_t mode = 0;
        uint8_t cust_thresh = 60;
        if (nvs_get_u8(ht, NVS_KEY_THERM_MODE, &mode) == ESP_OK && mode == 1) {
            if (nvs_get_u8(ht, NVS_KEY_CUSTOM_THRESH, &cust_thresh) == ESP_OK &&
                thermal_clamp_custom_threshold((float)cust_thresh, &s_target_temp)) {
                ESP_LOGI(TAG, "Thermal mode: custom threshold (target %.0f°C)", s_target_temp);
            }
        }
        nvs_close(ht);
    }

    /* --- Start background task --- */
    BaseType_t rc = xTaskCreate(thermal_task, "thermal", 8192, NULL, 4, NULL);
    if (rc != pdPASS) {
        ESP_LOGE(TAG, "Failed to create thermal task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Thermal manager initialised (target=%.0f°C)", s_target_temp);
    return ESP_OK;
}

float thermal_manager_get_temp(void)   { return s_temp_c; }
float thermal_manager_get_cap(void)    { return s_cap; }
uint8_t thermal_manager_get_cap_pct(void) { return (uint8_t)(s_cap * 100.0f); }
bool thermal_manager_is_throttling(void)  { return s_throttling; }
bool thermal_manager_is_faulted(void)     { return s_faulted; }
bool thermal_manager_is_high_temp_profile(void) { return s_profile_high; }

void thermal_manager_set_profile(bool high_temp_profile)
{
    s_profile_high = high_temp_profile;
    s_target_temp = high_temp_profile ? THERMAL_TARGET_HI : THERMAL_TARGET_PLA;
    ESP_LOGI(TAG, "Thermal profile updated to: %s (target %.0f°C)",
             high_temp_profile ? "high-temp" : "pla", s_target_temp);
}

void thermal_manager_set_custom_threshold(float custom_target)
{
    if (thermal_clamp_custom_threshold(custom_target, &s_target_temp)) {
        ESP_LOGI(TAG, "Thermal custom threshold updated to: %.0f°C", s_target_temp);
    }
}

#if CONFIG_SMARTLAMP_TEST_API
void thermal_manager_set_mock_temp(float temp)
{
    s_mock_temp = temp;
    s_mock_active = true;
    ESP_LOGW(TAG, "[DEBUG] Thermal manager mock temperature set to %.1f°C", temp);
}

void thermal_manager_clear_mock_temp(void)
{
    s_mock_active = false;
    ESP_LOGW(TAG, "[DEBUG] Thermal manager mock temperature cleared");
}

void thermal_manager_set_mock_adc_mv(int mv)
{
    s_mock_adc_mv = mv;
    ESP_LOGW(TAG, "[DEBUG] Thermal manager mock ADC set to %d mV", mv);
}

void thermal_manager_clear_mock_adc(void)
{
    s_mock_adc_mv = -1;
    ESP_LOGW(TAG, "[DEBUG] Thermal manager mock ADC cleared");
}
#endif
