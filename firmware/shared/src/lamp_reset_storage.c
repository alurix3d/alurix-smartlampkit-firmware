// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Factory reset: the storage erasure (REQ §9.3)
 *
 * Its own translation unit so that firmware which does not link the effects
 * engine — the setup portal (BUG-379), and ESPHome through its YAML
 * `includes:` list (EH-04) — can run exactly the same erasure as the runtime
 * firmwares. lamp_reset.c adds the LED handling around it.
 */

#include "lamp_reset.h"

#include "nvs_flash.h"
#include "esp_partition.h"

/* A partition the table does not have is reported as ESP_ERR_NOT_FOUND: the
 * erasure did not happen, and the caller decides whether that matters. */
static esp_err_t erase_data_partition(esp_partition_subtype_t subtype, const char *label)
{
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, subtype, label);
    if (!part) {
        return ESP_ERR_NOT_FOUND;
    }
    return esp_partition_erase_range(part, 0, part->size);
}

lamp_factory_erase_result_t lamp_factory_erase_storage_checked(void)
{
    lamp_factory_erase_result_t res;

    nvs_flash_deinit();
    res.nvs = nvs_flash_erase();

    /* Each erase runs whatever the one before it returned: a partial wipe
     * still clears every store it can. */
    res.littlefs = erase_data_partition(ESP_PARTITION_SUBTYPE_ANY, "littlefs");
    res.coredump = erase_data_partition(ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    res.otadata  = erase_data_partition(ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    return res;
}

void lamp_factory_erase_storage(void)
{
    (void)lamp_factory_erase_storage_checked();
}
