// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * What lamp_factory_erase_storage_checked() got back from each erase
 * (BUG-350 / EH-04): ESP_OK, the erase's own error, or ESP_ERR_NOT_FOUND
 * when the partition table has no such partition.
 */
typedef struct {
    esp_err_t nvs;
    esp_err_t littlefs;
    esp_err_t coredump;
    esp_err_t otadata;
} lamp_factory_erase_result_t;

/**
 * lamp_factory_erase_storage(), reporting each partition's result. Every
 * erase is attempted whatever the earlier ones returned. Logs nothing: both
 * persistent stores are being erased, so the caller writes the record to
 * serial (ESPHome's 10 s hold does, EH-04).
 */
lamp_factory_erase_result_t lamp_factory_erase_storage_checked(void);

/**
 * The erasure alone: NVS, LittleFS, coredump and otadata. Touches no LED and
 * no effects engine, so the setup portal — which links neither — can call it
 * (BUG-379). Does not restart the device.
 */
void lamp_factory_erase_storage(void);

/**
 * Turns the lamp off, flashes the status LED, then lamp_factory_erase_storage().
 * Does not restart the device.
 */
void lamp_factory_erase_all(const char *log_tag, const char *reason);

/**
 * Calls lamp_factory_erase_all(), delays briefly, then restarts the device.
 */
_Noreturn void lamp_factory_reset(const char *log_tag, const char *reason);

#ifdef __cplusplus
}
#endif
