// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — LittleFS mount for the ESPHome build (BUG-281)
 *
 * Mounts the `littlefs` partition at /littlefs with the same configuration
 * as firmware/shared/src/preset_manager.c (format_if_mount_failed = true), so
 * the persistent event log (lamp_event_log_helper.h, lamp_event_log_shim.c)
 * actually has a filesystem to write to. Before this component existed the
 * ESPHome build never mounted it — see __init__.py.
 *
 * Runs before boot_validate (BUS + 100) so the shared 3-strike module's own
 * event-log lines persist too. A mount failure is logged with its code and
 * marks the component failed, which HA surfaces as a device problem; the
 * lamp keeps running without a log rather than not at all.
 */

#pragma once

#include "esphome/core/component.h"
#include "esphome/core/log.h"

#include "esp_err.h"
#include "esp_littlefs.h"

extern "C" {
// firmware/shared/include/lamp_err_str.h — copied into src/ by the YAML
// `includes:` list; declared here directly so this component does not depend
// on the flat-copy include path (same pattern as boot_validate.h).
const char *lamp_err_str(esp_err_t err, char *buf, size_t len);
}

namespace esphome {
namespace lamp_littlefs {

static const char *const TAG = "lamp_fs";
static const char *const PARTITION_LABEL = "littlefs";
static const char *const MOUNT_POINT = "/littlefs";

class LampLittleFS : public Component {
 public:
  void setup() override {
    if (esp_littlefs_mounted(PARTITION_LABEL)) {
      ESP_LOGI(TAG, "LittleFS already mounted");
      this->mounted_ = true;
      return;
    }

    esp_vfs_littlefs_conf_t conf;
    memset(&conf, 0, sizeof(conf));
    conf.base_path = MOUNT_POINT;
    conf.partition_label = PARTITION_LABEL;
    // An unmountable partition (erased, or never formatted) is formatted on
    // the spot — exactly the state the zigbee test fixture's erase_region
    // leaves a bench board in, and the state a fresh partition table has.
    conf.format_if_mount_failed = true;
    conf.dont_mount = false;

    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
      char eb[48];
      ESP_LOGE(TAG, "LittleFS mount failed: %s — persistent event log unavailable this boot",
               lamp_err_str(err, eb, sizeof(eb)));
      this->mark_failed(LOG_STR("LittleFS mount failed"));
      return;
    }

    size_t total = 0, used = 0;
    esp_littlefs_info(PARTITION_LABEL, &total, &used);
    ESP_LOGI(TAG, "LittleFS mounted — %u / %u bytes used", (unsigned) used, (unsigned) total);
    this->mounted_ = true;
  }

  bool is_mounted() const { return this->mounted_; }

  // Before boot_validate (BUS + 100) and everything else: the event log has
  // to exist before the first component that writes to it.
  float get_setup_priority() const override { return setup_priority::BUS + 200.0f; }

  void dump_config() override {
    ESP_LOGCONFIG(TAG, "LittleFS: %s (partition '%s' at %s)", this->mounted_ ? "mounted" : "NOT MOUNTED",
                  PARTITION_LABEL, MOUNT_POINT);
  }

 protected:
  bool mounted_{false};
};

}  // namespace lamp_littlefs
}  // namespace esphome
