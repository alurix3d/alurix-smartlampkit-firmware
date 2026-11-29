// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Thermal Manager
 *
 * Reads the NTC thermistor via ADC, converts to °C using the
 * Steinhart-Hart beta equation, and runs a continuous micro-
 * throttling loop that silently reduces the effects engine's
 * render-time brightness cap without changing the user-visible
 * brightness value stored in the effect state.
 *
 * The user always sees and controls 0-100% brightness.  The thermal
 * cap is applied multiplicatively inside the render path — it is
 * never written back to the NVS state, never reflected in the REST
 * API brightness field, and never shown to the user.
 *
 * API summary:
 *   thermal_manager_init()       — calibrate ADC, start background task
 *   thermal_manager_get_temp()   — latest °C reading (NAN on fault)
 *   thermal_manager_get_cap()    — current render-time cap  0.0–1.0
 *   thermal_manager_get_cap_pct()— same value as 0–100 int
 *   thermal_manager_is_throttling() — true when cap < 1.0
 *
 * Thread safety: all public functions are safe to call from any task.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * Thermistor / ADC constants
 * ========================================================================= */

/** ADC channel for the NTC (GPIO3 = ADC1_CH3 on ESP32-C6). On the C6,
 *  GPIO0-6 are ADC1_CH0-6, so this equals LAMP_GPIO_NTC_ADC; thermal_manager.c
 *  fails the build if the two ever disagree (SH-07). */
#define THERMAL_ADC_CHANNEL     3       /* ADC_CHANNEL_3 */

/** Number of samples per reading; their median is used (BUG-221) */
#define THERMAL_SAMPLES         12

/** NTC beta coefficient (3950 is standard for most 10kΩ NTCs) */
#define THERMAL_NTC_BETA        3950.0f

/** NTC reference resistance at 25 °C in Ohms */
#define THERMAL_NTC_REF_R       10000.0f

/** Voltage divider series resistor in Ohms (R5 on PCB) */
#define THERMAL_SERIES_R        10000.0f

/** Reference supply voltage in volts */
#define THERMAL_VCC             3.3f

/** Fault detection: voltage below this (mV) = shorted thermistor */
#define THERMAL_FAULT_LOW_MV    50

/** Fault detection: voltage above this (mV) = open thermistor */
#define THERMAL_FAULT_HIGH_MV   3250

/* =========================================================================
 * Throttle algorithm constants
 * ========================================================================= */

/** Temperature (°C) above which micro-throttling begins for PLA enclosure */
#define THERMAL_TARGET_PLA      60.0f

/** Temperature (°C) above which micro-throttling begins for high-temp materials */
#define THERMAL_TARGET_HI       70.0f

/** Hysteresis band below target before cap recovers (°C) */
#define THERMAL_HYSTERESIS      2.0f

/** Cap step per throttle cycle (1% = imperceptible) */
#define THERMAL_STEP            0.01f

/** Minimum cap before emergency shutdown (10%) */
#define THERMAL_MIN_CAP         0.10f

/** Temperature at which we execute an emergency hard shutdown (°C) */
#define THERMAL_EMERGENCY_TEMP  80.0f

/** Custom thermal threshold bounds (°C) — capped strictly below emergency
 *  shutdown so micro-throttling always has headroom before the 80 °C blackout. */
#define THERMAL_CUSTOM_MIN_TEMP 40.0f
#define THERMAL_CUSTOM_MAX_TEMP 75.0f

/** Background task period in milliseconds */
#define THERMAL_POLL_MS         2000

/**
 * Validate and clamp a custom thermal threshold (°C) — SH-05.
 *
 * The API and NVS accept 40–80 °C, but a target at or near the 80 °C
 * emergency cutoff leaves the micro-throttle no room: the lamp would run at
 * full brightness until the emergency blackout. Values above
 * THERMAL_CUSTOM_MAX_TEMP are applied as THERMAL_CUSTOM_MAX_TEMP.
 *
 * @return false (and *out_target untouched) when outside 40–80 °C.
 */
static inline bool thermal_clamp_custom_threshold(float custom_target, float *out_target)
{
    if (!(custom_target >= THERMAL_CUSTOM_MIN_TEMP &&
          custom_target <= THERMAL_EMERGENCY_TEMP)) {
        return false;
    }
    if (custom_target > THERMAL_CUSTOM_MAX_TEMP) {
        custom_target = THERMAL_CUSTOM_MAX_TEMP;
    }
    if (out_target != NULL) {
        *out_target = custom_target;
    }
    return true;
}

/* =========================================================================
 * Public API
 * ========================================================================= */

/**
 * Initialise the ADC, calibration scheme, and start the background
 * thermal management task.  Call once during boot before starting the
 * effects engine render task.
 *
 * @param high_temp_profile  true → use THERMAL_TARGET_HI limit (PETG/ASA),
 *                           false → use THERMAL_TARGET_PLA (default)
 */
esp_err_t thermal_manager_init(bool high_temp_profile);

/** Return the most recently measured PCB temperature in °C.
 *  Returns NAN if the thermistor has faulted. */
float thermal_manager_get_temp(void);

/** Return the current render-time brightness cap (0.0–1.0).
 *  1.0 = no throttling, 0.0 = emergency off. */
float thermal_manager_get_cap(void);

/** Return the cap as an integer percentage (0–100). */
uint8_t thermal_manager_get_cap_pct(void);

/** Return true when the thermal cap is actively holding brightness below 100%. */
bool thermal_manager_is_throttling(void);

/** Return true when the thermistor ADC read indicates a hardware fault. */
bool thermal_manager_is_faulted(void);

/** Whether the high-temp enclosure profile is active (false = PLA). */
bool thermal_manager_is_high_temp_profile(void);

/**
 * Update the thermal profile at runtime.
 *
 * @param high_temp_profile  true → use THERMAL_TARGET_HI limit,
 *                           false → use THERMAL_TARGET_PLA limit
 */
void thermal_manager_set_profile(bool high_temp_profile);

/**
 * Set a custom thermal threshold temperature in °C.
 */
void thermal_manager_set_custom_threshold(float custom_target);

#if CONFIG_SMARTLAMP_TEST_API
/**
 * Override the ADC thermistor reading with a mock temperature for testing.
 * The background task will use this value until cleared.
 */
void thermal_manager_set_mock_temp(float temp);

/**
 * Clear the mock temperature and return to reading the physical ADC.
 */
void thermal_manager_clear_mock_temp(void);

/**
 * Override the raw thermistor ADC reading (millivolts) for testing.
 *
 * Unlike thermal_manager_set_mock_temp(), the injected value passes through
 * the 50-3250 mV fault-window classification, so the thermistor-fault
 * fallback path (75%% cap, fault event) is exercisable (BUG-123).
 * Test-API builds only.
 */
void thermal_manager_set_mock_adc_mv(int mv);

/**
 * Clear the mock ADC override and return to reading the physical ADC.
 */
void thermal_manager_clear_mock_adc(void);
#endif

#ifdef __cplusplus
}
#endif
