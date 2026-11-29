// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Custom RGBW Light Component for ESPHome
 *
 * Subclasses ESP32RMTLEDStripLightOutput to add native Color Temperature
 * support to the SK6812 RGBW addressable strip.
 *
 * This gives Home Assistant (BUG-212):
 *   - RGBW colour picker      (`rgbw` mode — colour wheel plus the WW die)
 *   - CT temperature slider   (`color_temp` mode — 153–333 mireds)
 *   - All addressable effects (Rainbow, Sparkle, Candle, etc.)
 *
 * The two are advertised as SEPARATE modes. The earlier combined
 * ColorMode::RGB_COLOR_TEMPERATURE maps to HA's `rgbww`, where HA
 * approximates a CT request server-side into RGB + two whites and never
 * reports a color_temp attribute — the firmware CT path was unreachable.
 * `{RGB_WHITE, COLOR_TEMPERATURE}` is the same split as custom-wifi's
 * `color` / `white` modes, so BUG-106 (CT clamping) and BUG-107 (mode
 * switching) are now observable on ESPHome too.
 *
 * Color temperature conversion uses the same algorithm as the Zigbee and
 * Custom Wi-Fi firmwares to ensure visual parity across all three.
 *
 * LINEAR OUTPUT CONTRACT:
 *   The mired→RGBW conversion outputs LINEAR values. They are written to
 *   the strip through ESPColorView, which applies the light's local
 *   brightness and gamma_correct: 2.2 downstream — exactly as the base
 *   class's own RGB path does. Do NOT pre-multiply brightness here (the
 *   pre-BUG-212 code did, and would have dimmed twice).
 */

#pragma once

#include "led_strip.h"
#include "esphome/components/light/light_state.h"
#include "esphome/components/light/transformers.h"
#include "esphome/core/helpers.h"

#if __has_include("color_math.h")
#include "color_math.h"
#elif __has_include("../../../color_math.h")
#include "../../../color_math.h"
#else
#include "../../../shared/include/color_math.h"
#endif

namespace esphome {
namespace smart_lamp {

/* =========================================================================
 * Color Math — delegates to firmware/shared/src/color_math.c (EH-13)
 *
 * color_math.h / color_math.c are compiled into the ESPHome build via the
 * YAML `includes:` list so all firmwares share a single mired_to_rgbw()
 * implementation and CT_MIRED_MIN / CT_MIRED_MAX bounds.
 * ========================================================================= */

struct RGBW {
  uint8_t r, g, b, w;
};

static inline RGBW mired_to_rgbw(uint16_t mired) {
  rgbw_color_t c = color_math_mired_to_rgbw(mired);
  return {c.r, c.g, c.b, c.w};
}

/* =========================================================================
 * SmartLampRGBWLight — extends ESP32 RMT LED strip with CT support
 * ========================================================================= */

class SmartLampRGBWLight : public esp32_rmt_led_strip::ESP32RMTLEDStripLightOutput {
 public:
  /**
   * Advertise RGBW and Color Temperature as two separate modes.
   *
   * HA's ESPHome integration maps RGB_WHITE → `rgbw` and COLOR_TEMPERATURE →
   * `color_temp`, so supported_color_modes becomes ['color_temp', 'rgbw']
   * with min/max mireds — and a CT command arrives here in
   * ColorMode::COLOR_TEMPERATURE instead of being folded into rgbww.
   */
  light::LightTraits get_traits() override {
    auto traits = light::LightTraits();
    traits.set_supported_color_modes({
        light::ColorMode::RGB_WHITE,
        light::ColorMode::COLOR_TEMPERATURE,
    });
    traits.set_min_mireds(CT_MIRED_MIN);  // 6500K
    traits.set_max_mireds(CT_MIRED_MAX);  // 3000K
    return traits;
  }

  /**
   * Fill the frame buffer from the light's current values.
   *
   * update_state() is what the framework calls whenever current_values
   * change (a call, or every tick of a transition); write_state() — left to
   * the base class — is what pushes the buffer to the RMT peripheral. The
   * pre-BUG-212 code did the CT render inside write_state() and then
   * called schedule_show(), which asks for another write_state() instead of
   * transmitting — it would have looped without ever lighting the strip.
   *
   * In COLOR_TEMPERATURE mode the base class's color_from_light_color_values()
   * yields black (the mode has neither the RGB nor the WHITE capability), so
   * this override computes the crossfade colour itself. Every other mode,
   * and every frame while an effect owns the buffer, is the base class's.
   */
  void update_state(light::LightState *state) override {
    const auto &val = state->current_values;
    if (val.get_color_mode() != light::ColorMode::COLOR_TEMPERATURE) {
      esp32_rmt_led_strip::ESP32RMTLEDStripLightOutput::update_state(state);
      return;
    }

    // Same brightness handling as AddressableLight::update_state(): the
    // correction applies brightness (and gamma) when the view is written.
    auto max_brightness = light::to_uint8_scale(val.get_brightness() * val.get_state());
    this->correction_.set_local_brightness(max_brightness);

    if (this->is_effect_active())
      return;

    RGBW c = mired_to_rgbw((uint16_t)(val.get_color_temperature() + 0.5f));
    this->all() = Color(c.r, c.g, c.b, c.w);
    this->schedule_show();
  }

  /**
   * Override local brightness (0-255) for synchronous boot animations
   * (e.g. celebration_wipe) that write through ESPColorView while the light
   * entity itself may be logically OFF (local_brightness_ == 0).
   * Call update_state(state) + write_state(state) afterwards to restore the
   * light's true state and local_brightness_.
   */
  void set_local_brightness(uint8_t brightness) {
    this->correction_.set_local_brightness(brightness);
  }

  /**
   * Transition in value space, not pixel space.
   *
   * AddressableLight's default AddressableLightTransformer lerps each pixel
   * towards color_from_light_color_values(target) — black for a CT-mode
   * target — and never calls update_state() at the end, so a transition into
   * CT mode would have finished dark. LightTransitionTransformer interpolates
   * the LightColorValues (brightness, colour temperature, …) and feeds every
   * step through update_state() above, so both modes fade correctly. Mode
   * changes go through off, as ESPHome does for every non-addressable light.
   */
  std::unique_ptr<light::LightTransformer> create_default_transition() override {
    return std::make_unique<light::LightTransitionTransformer>();
  }

  void dump_config() override {
    esp32_rmt_led_strip::ESP32RMTLEDStripLightOutput::dump_config();
    ESP_LOGCONFIG("smart_lamp", "  Color Temperature: %d-%d mireds (%.0f-%.0fK)",
                  CT_MIRED_MIN, CT_MIRED_MAX,
                  1000000.0f / CT_MIRED_MAX, 1000000.0f / CT_MIRED_MIN);
  }
};

}  // namespace smart_lamp
}  // namespace esphome
