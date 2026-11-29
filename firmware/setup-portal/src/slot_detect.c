// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — OTA Slot Detection
 *
 * Reads the esp_app_desc_t from each OTA partition to determine
 * which firmware is currently loaded in each slot.
 */

#include "slot_detect.h"
#include "lamp_version_compare.h"

#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "lamp_err_str.h"

static const char *TAG = "slot-detect";

/**
 * Map an ESP-IDF project_name to a friendly firmware name.
 * Each firmware's CMakeLists.txt sets the project() name.
 */
static void map_project_name(const char *project_name, char *out, size_t out_len)
{
    if (strstr(project_name, "custom-wifi") != NULL) {
        strncpy(out, "custom-wifi", out_len - 1);
    } else if (strstr(project_name, "zigbee") != NULL) {
        strncpy(out, "zigbee", out_len - 1);
    } else if (strstr(project_name, "setup-portal") != NULL) {
        strncpy(out, "portal", out_len - 1);
    } else if (strlen(project_name) > 0) {
        /* ESPHome uses "smart-lamp" as the project name (from YAML name field).
         * Any other non-empty project name is likely ESPHome. */
        strncpy(out, "esphome", out_len - 1);
    } else {
        strncpy(out, "unknown", out_len - 1);
    }
    out[out_len - 1] = '\0';
}

/**
 * Read a single OTA partition's app descriptor.
 * Uses esp_image_verify() to confirm the FULL image is valid, not
 * just the app descriptor header.  A partially-written download
 * will have a valid descriptor but corrupt code sections.
 */
static void read_slot(esp_partition_subtype_t subtype, slot_entry_t *entry)
{
    memset(entry, 0, sizeof(*entry));
    entry->valid = false;

    const esp_partition_t *part = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, subtype, NULL);
    if (part == NULL) {
        ESP_LOGW(TAG, "Partition subtype 0x%x not found", subtype);
        strncpy(entry->name, "empty", sizeof(entry->name) - 1);
        return;
    }

    esp_app_desc_t app_desc;
    esp_err_t err = esp_ota_get_partition_description(part, &app_desc);
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGW(TAG, "Cannot read app desc from %s: %s",
                 part->label, lamp_err_str(err, eb, sizeof(eb)));
        strncpy(entry->name, "invalid", sizeof(entry->name) - 1);
        return;
    }

    /* Map the raw project name to a friendly name */
    map_project_name(app_desc.project_name, entry->name, sizeof(entry->name));
    strncpy(entry->version, app_desc.version, sizeof(entry->version) - 1);
    entry->version[sizeof(entry->version) - 1] = '\0';

    /* Verify the FULL image, not just the descriptor header.
     * esp_image_verify checks the image hash and structure.  A
     * partially-written binary will fail this check. */
    esp_image_metadata_t img_meta;
    const esp_partition_pos_t part_pos = {
        .offset = part->address,
        .size   = part->size,
    };
    err = esp_image_verify(ESP_IMAGE_VERIFY, &part_pos, &img_meta);
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGW(TAG, "Slot %s: app desc valid but image verify FAILED (%s) — partial write?",
                 part->label, lamp_err_str(err, eb, sizeof(eb)));
        /* Name/version are populated for informational purposes, but
         * valid=false prevents this slot from being used for boot. */
        return;
    }

    entry->valid = true;

    /* SP-04: otadata's verdict, while it lasts. Every erasing path into the
     * portal (button reset, Wi-Fi fallback, BUG-140's 3-strike) wipes it,
     * but the bootloader's own fallback to factory, after an image that
     * failed its first boot, leaves that image's ABORTED entry behind. */
    esp_ota_img_states_t st = ESP_OTA_IMG_UNDEFINED;
    entry->rejected = slot_ota_state_rejects(
        esp_ota_get_state_partition(part, &st) == ESP_OK, st);
    if (entry->rejected) {
        ESP_LOGW(TAG, "Slot %s: rejected by otadata (%d)", part->label, (int)st);
    }

    ESP_LOGI(TAG, "Slot %s: project='%s' → name='%s', version='%s'",
             part->label, app_desc.project_name, entry->name, entry->version);
}

esp_err_t slot_detect_read(slot_info_t *info)
{
    if (info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(info, 0, sizeof(*info));

    read_slot(ESP_PARTITION_SUBTYPE_APP_OTA_0, &info->ota0);
    read_slot(ESP_PARTITION_SUBTYPE_APP_OTA_1, &info->ota1);

    ESP_LOGI(TAG, "Slot summary: ota_0=[%s %s] ota_1=[%s %s]",
             info->ota0.name, info->ota0.version,
             info->ota1.name, info->ota1.version);

    return ESP_OK;
}
#endif /* ESP_PLATFORM */

/* esp_ota_img_states_t (esp_ota_ops.h), pinned for the device build. */
#define SLOT_OTA_IMG_INVALID 3u
#define SLOT_OTA_IMG_ABORTED 4u
#ifdef ESP_PLATFORM
_Static_assert(ESP_OTA_IMG_INVALID == SLOT_OTA_IMG_INVALID &&
               ESP_OTA_IMG_ABORTED == SLOT_OTA_IMG_ABORTED,
               "esp_ota_img_states_t moved");
#endif

bool slot_ota_state_rejects(bool have_state, unsigned state)
{
    return have_state &&
           (state == SLOT_OTA_IMG_INVALID || state == SLOT_OTA_IMG_ABORTED);
}

/* SP-04: the slots are symmetric (AGENTS.md §5) and every runtime updates
 * itself into esp_ota_get_next_update_partition(), so after any self-update a
 * firmware can sit in either slot — or in both, the new copy and the old. The
 * portal used to boot ota_1 for zigbee and ota_0 for everything else, which
 * then started the stale copy, or a different firmware entirely, while the
 * page called the chosen one "Ready". These read where the images really are. */

static bool slot_is(const slot_entry_t *e, const char *fw_name)
{
    return e->valid && strcmp(e->name, fw_name) == 0;
}

int slot_choose_boot(const slot_info_t *info, const char *fw_name)
{
    if (info == NULL || fw_name == NULL || fw_name[0] == '\0') {
        return -1;
    }
    bool in0 = slot_is(&info->ota0, fw_name);
    bool in1 = slot_is(&info->ota1, fw_name);
    if (in0 && in1) {
        /* Both: the new copy and the one it replaced. A copy the bootloader
         * rolled back from is never preferred: otherwise a newer image that
         * crashes before mark-valid is chosen on every pass through the
         * portal. Ties and versions that do not parse keep ota_0. */
        if (info->ota0.rejected != info->ota1.rejected) {
            return info->ota0.rejected ? 1 : 0;
        }
        return lamp_version_is_newer(info->ota1.version, info->ota0.version) ? 1 : 0;
    }
    if (in0) return 0;
    if (in1) return 1;
    return -1;
}

bool slot_has_firmware(const slot_info_t *info, const char *fw_name)
{
    /* "Ready" on the page means exactly "reboot can boot it". */
    return slot_choose_boot(info, fw_name) >= 0;
}

int slot_choose_target_index(const slot_info_t *info, const char *fw_name)
{
    if (info != NULL && fw_name != NULL && fw_name[0] != '\0') {
        bool in0 = slot_is(&info->ota0, fw_name);
        bool in1 = slot_is(&info->ota1, fw_name);
        /* Already in one slot: replace that copy, keep the other firmware. */
        if (in0 != in1) return in0 ? 0 : 1;

        /* An empty or broken slot costs nothing to overwrite. */
        if (!info->ota0.valid && info->ota1.valid) return 0;
        if (info->ota0.valid && !info->ota1.valid) return 1;

        /* One firmware in both slots (a self-update's new and old copy):
         * overwrite the copy reboot would not start (rejected, else older). */
        if (info->ota0.valid && strcmp(info->ota0.name, info->ota1.name) == 0) {
            return 1 - slot_choose_boot(info, info->ota0.name);
        }
    }
    /* Two different firmwares, or nothing to go on: the shipped layout
     * (zigbee in ota_1, the Wi-Fi firmwares in ota_0). */
    if (fw_name != NULL && strcmp(fw_name, "zigbee") == 0) {
        return 1;
    }
    return 0;
}

#ifdef ESP_PLATFORM
static esp_partition_subtype_t slot_subtype(int idx)
{
    return idx == 1 ? ESP_PARTITION_SUBTYPE_APP_OTA_1 : ESP_PARTITION_SUBTYPE_APP_OTA_0;
}

int slot_target_for_firmware(const char *fw_name)
{
    slot_info_t info;
    slot_detect_read(&info);
    return slot_subtype(slot_choose_target_index(&info, fw_name));
}

const esp_partition_t *slot_boot_partition(const slot_info_t *info, const char *fw_name)
{
    int idx = slot_choose_boot(info, fw_name);
    if (idx < 0) {
        return NULL;
    }
    return esp_partition_find_first(ESP_PARTITION_TYPE_APP, slot_subtype(idx), NULL);
}
#endif /* ESP_PLATFORM */
