// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — OTA Slot Detection
 *
 * Reads the esp_app_desc_t from each OTA partition to determine
 * which firmware is currently loaded in each slot.
 */

#pragma once

#include <stdbool.h>
#ifdef ESP_PLATFORM
#include "esp_err.h"
#include "esp_partition.h"
#endif

/** Information about a single OTA slot. */
typedef struct {
    char name[32];       /**< Firmware project name (e.g., "custom-wifi") */
    char version[32];    /**< Firmware version string */
    bool valid;          /**< true if partition has a valid app image */
    bool rejected;       /**< otadata marks the image ABORTED or INVALID */
} slot_entry_t;

/** Information about all OTA slots. */
typedef struct {
    slot_entry_t ota0;
    slot_entry_t ota1;
} slot_info_t;

/* The three choices below are pure (no ESP-IDF) and host-tested in
 * firmware/tests/host/test_portal_slot_detect.c (SP-04). */

/**
 * Check if a specific firmware is available in any OTA slot — exactly when
 * slot_choose_boot() finds one, so the page's "Ready" and reboot agree.
 *
 * @param info      Slot info from slot_detect_read()
 * @param fw_name   Firmware name to look for (e.g., "custom-wifi")
 * @return true if the firmware is present in a valid slot
 */
bool slot_has_firmware(const slot_info_t *info, const char *fw_name);

/**
 * Whether otadata's state for a slot rejects its image: the rollback
 * bootloader writes ESP_OTA_IMG_ABORTED for an image that did not validate
 * on its first boot, and an app that gives up on itself writes
 * ESP_OTA_IMG_INVALID. No entry (erased otadata), NEW, PENDING_VERIFY, VALID
 * and UNDEFINED are not a rejection.
 *
 * @param have_state  esp_ota_get_state_partition() returned ESP_OK
 * @param state       the esp_ota_img_states_t it returned
 */
bool slot_ota_state_rejects(bool have_state, unsigned state);

/**
 * Choose which OTA slot index (0 for ota_0, 1 for ota_1) to boot for a
 * given firmware name. If both slots contain valid images of fw_name, a
 * copy otadata rejected is never preferred; otherwise prefers the slot with
 * the strictly newer semver; a tie, or a version that does not parse, keeps
 * ota_0. A lone rejected copy is still booted, as it always was.
 *
 * @param info      Slot info from slot_detect_read()
 * @param fw_name   Firmware name to boot ("custom-wifi", "esphome", "zigbee")
 * @return 0 for ota_0, 1 for ota_1, or -1 if neither slot holds a valid image
 */
int slot_choose_boot(const slot_info_t *info, const char *fw_name);

/**
 * Choose which OTA slot index (0 for ota_0, 1 for ota_1) to overwrite when
 * downloading fw_name: the slot already holding fw_name, else an empty or
 * invalid slot, else the copy of one firmware that reboot would not start
 * (the rejected or older one), else the
 * shipped layout (zigbee → ota_1, the Wi-Fi firmwares → ota_0).
 *
 * @param info      Slot info from slot_detect_read()
 * @param fw_name   Firmware name being downloaded
 * @return 0 for ota_0, 1 for ota_1
 */
int slot_choose_target_index(const slot_info_t *info, const char *fw_name);

#ifdef ESP_PLATFORM
/**
 * Read firmware identity from both OTA partitions.
 *
 * Reads the esp_app_desc_t header from ota_0 and ota_1 to determine
 * what firmware is in each slot. The project_name field is mapped to
 * a friendly name:
 *   "smart-lamp-custom-wifi" → "custom-wifi"
 *   "smart-lamp"             → "esphome"   (ESPHome default project name)
 *   "smart-lamp-zigbee"      → "zigbee"
 *
 * @param[out] info  Populated with slot information
 * @return ESP_OK on success (even if slots are empty/invalid)
 */
esp_err_t slot_detect_read(slot_info_t *info);

/**
 * Get the target OTA partition subtype for a firmware name (reads both
 * slots; see slot_choose_target_index()).
 *
 * @param fw_name   Firmware name
 * @return ESP_PARTITION_SUBTYPE_APP_OTA_0 or _OTA_1
 */
int slot_target_for_firmware(const char *fw_name);

/**
 * The partition slot_choose_boot() picks for fw_name.
 *
 * @param info      Slot info from slot_detect_read()
 * @param fw_name   Firmware name to boot ("custom-wifi", "esphome", "zigbee")
 * @return Matching esp_partition_t *, or NULL if no valid slot holds it
 */
const esp_partition_t *slot_boot_partition(const slot_info_t *info, const char *fw_name);
#endif
