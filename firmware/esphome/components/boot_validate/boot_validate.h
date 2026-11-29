// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot Validation ESPHome Component (BUG-140)
 *
 * Bridges ESPHome to the SHARED boot-validation module
 * (firmware/shared/src/lamp_boot_validate.c — compiled into this build via
 * the YAML `includes:` list), so all three OTA-capable firmwares run the
 * same 3-strike counter against the same NVS key.
 *
 * setup() runs at very-early priority — before Wi-Fi, the light, and every
 * other component — mirroring the "first thing in app_main, right after
 * NVS init" placement in custom-wifi and zigbee. NVS itself is initialised
 * by esp32::setup_preferences() in app_main, before any component setup.
 *
 * Mark-valid: ESPHome's safe_mode (with esp32 enable_ota_rollback) calls
 * esp_ota_mark_app_valid_cancel_rollback() at boot_is_good_after — the
 * spec's 30 s crash-free criterion. The shared validation task started here
 * fires at
 * the same 30 s and additionally clears the boot-fail counter; its own
 * mark call is idempotent with safe_mode's (whichever fires first wins,
 * the other is a no-op).
 *
 * Spec: docs/ota-architecture.md §5 (D9.1–D9.4).
 */

#pragma once

#include "esphome/core/component.h"
#include "esphome/core/log.h"

#include "esp_err.h"

extern "C" {
// From firmware/shared/include/lamp_boot_validate.h (copied into src/ by
// the YAML `includes:` list; declared here directly so this component does
// not depend on the flat-copy include path).
bool lamp_boot_validate_early(void);
esp_err_t lamp_boot_validate_start(void);
}

namespace esphome {
namespace boot_validate {

static const char *const TAG = "boot_validate";

class BootValidate : public Component {
 public:
  void setup() override {
    // 3-strike counter (D9.2): counts only when the running image is
    // PENDING_VERIFY; on the third un-validated boot it erases otadata and
    // restarts into the setup portal (NVS preserved) — setup() then never
    // returns.
    lamp_boot_validate_early();
    // Start the 30 s validation task: clears the counter, and marks the
    // image valid if
    // still pending (idempotent with safe_mode's mark).
    lamp_boot_validate_start();
  }

  // Before every other component (BUS = 1000 is the highest named
  // priority) — the counter must run before Wi-Fi/light/API setup, exactly
  // as it runs before Wi-Fi/Zigbee/effects in the C firmwares.
  float get_setup_priority() const override { return setup_priority::BUS + 100.0f; }

  void dump_config() override {
    ESP_LOGCONFIG(TAG, "Boot validation: shared 3-strike counter armed (BUG-140)");
  }
};

}  // namespace boot_validate
}  // namespace esphome
