// SPDX-License-Identifier: GPL-3.0-only
#pragma once

/**
 * Alurix Smart Lamp Kit — ESPHome Thermal Mock Injection (BUG-215, BUG-223)
 *
 * Test-only overrides for the NTC pipeline, so the §4.2 throttle algorithm
 * can be driven through throttle / hysteresis / recovery / emergency without
 * a heat gun, and the BUG-221 glitch defence can be exercised without an
 * actual ADC glitch.
 *
 * ESPHome does not link firmware/shared/thermal_manager.c and does not run the
 * shared event-log serial listener, so neither the CONFIG_SMARTLAMP_TEST_API
 * hooks nor the BUG-137 TEST:* commands reach it. This is its equivalent seam.
 *
 * Two seams, at two levels of the pipeline:
 *   1. Temperature (BUG-215): lamp_test_set_mock_temp() replaces the converted
 *      temperature — applied as a filter on pcb_temp, downstream of the
 *      calibration offset, so the injected value is the number the throttle
 *      lambda compares to the target.
 *   2. ADC samples (BUG-223): lamp_test_inject_adc_glitch(zero_samples, polls)
 *      zeroes the first `zero_samples` of the THERMAL_SAMPLES reads for the
 *      next `polls` polls — the ~0-raw burst from HIL run 31724898613,
 *      injected where the median sees it. 6 of 12 must leave the reading
 *      untouched; 12 of 12 must be HELD for one poll and only confirm as a
 *      fault on the second.
 *
 * Gated on SMARTLAMP_TEST_API, which only the bench-only test overlay
 * (alurix-smart-lamp-kit.test.yaml) defines. Without it the setters do not
 * exist and the apply functions are inline identities, so a production build
 * carries no mock state and no branch.
 */

#ifdef SMARTLAMP_TEST_API

#include "esp_log.h"

static bool  mock_temp_active = false;
static float mock_temp_c      = 0.0f;

inline void lamp_test_set_mock_temp(float temp_c) {
    mock_temp_c      = temp_c;
    mock_temp_active = true;
    ESP_LOGW("thermal", "TEST BUILD: mock temperature engaged at %.1fC", temp_c);
}

inline void lamp_test_clear_mock_temp() {
    mock_temp_active = false;
    ESP_LOGW("thermal", "TEST BUILD: mock temperature cleared, reading physical ADC");
}

/* Applied as a filter on pcb_temp, downstream of the calibration offset, so the
 * injected value is the same number the throttle lambda compares to the target. */
inline float lamp_test_apply_mock_temp(float measured_c) {
    return mock_temp_active ? mock_temp_c : measured_c;
}

/* ---- ADC glitch seam (BUG-223) ---- */

static int mock_glitch_zero_samples = 0;   /* samples per poll to zero      */
static int mock_glitch_polls_left   = 0;   /* polls the glitch still covers */

inline void lamp_test_inject_adc_glitch(int zero_samples, int polls) {
    mock_glitch_zero_samples = zero_samples < 0 ? 0 : zero_samples;
    mock_glitch_polls_left   = polls < 0 ? 0 : polls;
    ESP_LOGW("thermal", "TEST BUILD: ADC glitch armed — %d zero samples/poll for %d poll(s)",
             mock_glitch_zero_samples, mock_glitch_polls_left);
}

/* Called per sample inside read_c6_adc_voltage_ex(). */
inline int lamp_test_apply_adc_glitch(int sample_index, int measured_mv) {
    if (mock_glitch_polls_left > 0 && sample_index < mock_glitch_zero_samples) return 0;
    return measured_mv;
}

/* Called once at the end of every poll. */
inline void lamp_test_adc_poll_done() {
    if (mock_glitch_polls_left > 0) {
        mock_glitch_polls_left--;
        if (mock_glitch_polls_left == 0) {
            ESP_LOGW("thermal", "TEST BUILD: ADC glitch expired, reading physical samples");
        }
    }
}

#else /* production build — the seams compile away entirely */

inline float lamp_test_apply_mock_temp(float measured_c) {
    return measured_c;
}

inline int lamp_test_apply_adc_glitch(int sample_index, int measured_mv) {
    (void)sample_index;
    return measured_mv;
}

inline void lamp_test_adc_poll_done() {}

#endif /* SMARTLAMP_TEST_API */
