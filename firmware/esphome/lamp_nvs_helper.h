// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "nvs_flash.h"
#include "nvs.h"
#include <string.h>
#include <string>
#include "esphome/core/log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "lamp_nvs.h"

static const char *TAG_NVS = "nvs_helper";

// Fetch the enclosure limit (60 for PLA, 70 for High Temp)
inline int read_nvs_enclosure_temp() {
    int max_temp = 60; // BUG-96: Default PLA matches THERMAL_TARGET_PLA = 60°C
    nvs_handle_t handle;
    
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &handle) == ESP_OK) {
        char enclosure[32] = {0};
        size_t len = sizeof(enclosure);
        if (nvs_get_str(handle, NVS_KEY_ENCLOSURE, enclosure, &len) == ESP_OK) {
            if (strcmp(enclosure, "high-temp") == 0) {
                max_temp = 70;  // BUG-96: Match THERMAL_TARGET_HI = 70°C
                ESP_LOGI(TAG_NVS, "Enclosure set to high-temp. Max temp: 70C");
            } else {
                ESP_LOGI(TAG_NVS, "Enclosure set to pla. Max temp: 60C");
            }
        }
        nvs_close(handle);
    } else {
        ESP_LOGE(TAG_NVS, "Failed to open NVS dev_config. Defaulting to 60C");
    }
    
    return max_temp;
}

inline void write_nvs_enclosure(const char *enclosure) {
    nvs_handle_t handle;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &handle) == ESP_OK) {
        char current[32] = {0};
        size_t len = sizeof(current);
        if (nvs_get_str(handle, NVS_KEY_ENCLOSURE, current, &len) == ESP_OK &&
            strcmp(current, enclosure) == 0) {
            nvs_close(handle);
            return;
        }
        esp_err_t err = nvs_set_str(handle, NVS_KEY_ENCLOSURE, enclosure);
        if (err == ESP_OK) {
            nvs_commit(handle);
            ESP_LOGI(TAG_NVS, "Saved enclosure profile to NVS: %s", enclosure);
        } else {
            ESP_LOGE(TAG_NVS, "Failed to write enclosure profile to NVS: %d", err);
        }
        nvs_close(handle);
    } else {
        ESP_LOGE(TAG_NVS, "Failed to open NVS dev_config to write enclosure");
    }
}

inline std::string read_nvs_string(const char* key) {
    nvs_handle_t my_handle;
    esp_err_t err;
    std::string result = "";
    
    // Wi-Fi credentials are saved in the "wifi_creds" namespace by the setup portal
    err = nvs_open(NVS_NS_WIFI_CREDS, NVS_READONLY, &my_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG_NVS, "nvs_open wifi_creds failed: %d", err);
        return result;
    }
    
    size_t required_size = 0;
    err = nvs_get_str(my_handle, key, NULL, &required_size);
    if (err == ESP_OK && required_size > 0) {
        char* buf = (char*)malloc(required_size);
        err = nvs_get_str(my_handle, key, buf, &required_size);
        if (err == ESP_OK) {
            result = std::string(buf);
            ESP_LOGI(TAG_NVS, "Successfully extracted '%s' (<redacted>, %u bytes)",
                     key, (unsigned)result.length());
        } else {
            ESP_LOGE(TAG_NVS, "Failed to read '%s' buffer. Err: %d", key, err);
        }
        free(buf);
    } else {
        ESP_LOGE(TAG_NVS, "Failed to find key '%s'. Err: %d", key, err);
    }
    nvs_close(my_handle);
    return result;
}

inline uint8_t read_nvs_first_connect() {
    uint8_t first_connect = 0;
    nvs_handle_t handle;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &handle) == ESP_OK) {
        if (nvs_get_u8(handle, NVS_KEY_FIRST_CONNECT, &first_connect) == ESP_OK) {
            ESP_LOGI(TAG_NVS, "Loaded first_connect flag from NVS: %d", first_connect);
        } else {
            ESP_LOGI(TAG_NVS, "first_connect key not found, assuming 0");
        }
        nvs_close(handle);
    } else {
        ESP_LOGE(TAG_NVS, "Failed to open NVS dev_config. Defaulting first_connect to 0");
    }
    return first_connect;
}

#ifdef SMARTLAMP_TEST_API
/**
 * BUG-164 (TC-VIS-09): arm the first-connect flag so the next boot plays the
 * celebration wipe.
 *
 * In the field this flag is set by the setup portal on provisioning, which a
 * bench test cannot reach without a full factory-reset-and-reprovision cycle.
 * Compiled ONLY into the bench test overlay (alurix-smart-lamp-kit.test.yaml,
 * -DSMARTLAMP_TEST_API) — same seam policy as lamp_thermal_mock.h. Production
 * builds never contain it, so no shipped firmware can be made to replay the
 * celebration remotely.
 */
inline void lamp_test_arm_first_connect() {
    nvs_handle_t handle;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u8(handle, NVS_KEY_FIRST_CONNECT, 1);
        nvs_commit(handle);
        nvs_close(handle);
        ESP_LOGI(TAG_NVS, "TEST: armed first_connect flag in NVS");
    } else {
        ESP_LOGE(TAG_NVS, "TEST: failed to open NVS dev_config to arm first_connect");
    }
}
#endif  // SMARTLAMP_TEST_API

inline void clear_nvs_first_connect() {
    nvs_handle_t handle;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &handle) == ESP_OK) {
        nvs_set_u8(handle, NVS_KEY_FIRST_CONNECT, 0);
        nvs_commit(handle);
        nvs_close(handle);
        ESP_LOGI(TAG_NVS, "Cleared first_connect flag in NVS");
    } else {
        ESP_LOGE(TAG_NVS, "Failed to open NVS dev_config to clear first_connect");
    }
}

// Fetch the hardware thermal offset (defined in tenths of a degree in NVS_NS_THERMAL)
inline float read_nvs_thermal_offset() {
    float offset = -1.38f; // BUG-96: Rev-B calibration default (was -3.92 V1 value)
    nvs_handle_t handle;
    
    // NVS_NS_THERMAL is defined in lamp_nvs.h
    if (nvs_open(NVS_NS_THERMAL, NVS_READONLY, &handle) == ESP_OK) {
        int8_t nvs_val = 0;
        if (nvs_get_i8(handle, NVS_KEY_TEMP_OFFSET, &nvs_val) == ESP_OK) {
            offset = (float)nvs_val / 10.0f;
            ESP_LOGI(TAG_NVS, "Loaded thermal offset from NVS: %.2fC", offset);
        } else {
            // NVS key missing (setup portal didn't write it or erased)
            ESP_LOGI(TAG_NVS, "Thermal offset key not found, using default: -1.38C");
        }
        nvs_close(handle);
    } else {
        ESP_LOGE(TAG_NVS, "Failed to open NVS thermal namespace. Defaulting to -1.38C offset");
    }
    return offset;
}

#include "lamp_boot_power.h"

/**
 * EH-10 / BUG-246: the power-on behavior every firmware shares — the
 * canonical NVS_KEY_BOOT_POWER byte (the lamp_boot_power_t value) in
 * dev_config. ESPHome's select shows it in its own option order; the
 * conversion is lamp_boot_power_{from,to}_esphome_select(), never here.
 *
 * An absent key (a device no firmware has set it on) or a byte this
 * firmware does not know reads as RESTORE, the same default the C
 * firmwares' readers apply.
 */
inline lamp_boot_power_t read_nvs_boot_power() {
    lamp_boot_power_t mode = LAMP_BOOT_POWER_RESTORE;
    nvs_handle_t handle;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &handle) != ESP_OK) {
        ESP_LOGW(TAG_NVS, "Failed to open NVS dev_config. Power-on behavior defaults to restore");
        return mode;
    }
    uint8_t raw = 0;
    esp_err_t err = nvs_get_u8(handle, NVS_KEY_BOOT_POWER, &raw);
    nvs_close(handle);
    if (err == ESP_OK) {
        mode = lamp_boot_power_from_canonical(raw);
        ESP_LOGI(TAG_NVS, "Loaded boot_pwr from NVS: %u (%s)",
                 (unsigned)raw, lamp_boot_power_name(mode));
    } else {
        ESP_LOGI(TAG_NVS, "boot_pwr key not found, assuming restore");
    }
    return mode;
}

/** EH-10: persist a power-on behavior chosen on this firmware. */
inline void write_nvs_boot_power(lamp_boot_power_t mode) {
    nvs_handle_t handle;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &handle) != ESP_OK) {
        ESP_LOGE(TAG_NVS, "Failed to open NVS dev_config to write boot_pwr");
        return;
    }
    uint8_t current = 0;
    if (nvs_get_u8(handle, NVS_KEY_BOOT_POWER, &current) == ESP_OK &&
        current == (uint8_t)mode) {
        nvs_close(handle);
        return;
    }
    esp_err_t err = nvs_set_u8(handle, NVS_KEY_BOOT_POWER, (uint8_t)mode);
    if (err == ESP_OK) err = nvs_commit(handle);
    nvs_close(handle);
    if (err == ESP_OK) {
        ESP_LOGI(TAG_NVS, "Saved boot_pwr to NVS: %u (%s)",
                 (unsigned)mode, lamp_boot_power_name(mode));
    } else {
        ESP_LOGE(TAG_NVS, "Failed to write boot_pwr to NVS: %d", err);
    }
}
