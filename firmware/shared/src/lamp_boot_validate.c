// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot Validation & 3-Strike Factory Fallback (BUG-140)
 *
 * Implements docs/ota-architecture.md §5 (D9.1–D9.4). See
 * lamp_boot_validate.h for the contract and the episode semantics.
 *
 * Host tests: firmware/tests/host/test_boot_validate.c compiles this file
 * via #include after shimming esp_ota_ops / esp_partition / FreeRTOS /
 * esp_system (the test_ota_download.c pattern).
 */

#include "lamp_boot_validate.h"
#include "lamp_nvs.h"
#include "lamp_err_str.h"
#include "event_log.h"

#include "nvs.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *BV_TAG = "boot_validate";

/* ---------------------------------------------------------------------- */

/** Write NVS_KEY_BOOT_FAILS = value on an open handle and commit. */
static bool boot_fails_write_handle(nvs_handle_t h, uint8_t value)
{
    char eb[LAMP_ERR_STR_LEN];
    esp_err_t err = nvs_set_u8(h, NVS_KEY_BOOT_FAILS, value);
    if (err != ESP_OK) {
        ESP_LOGW(BV_TAG, "Failed to write boot-fail counter=%u (%s)",
                 (unsigned)value, lamp_err_str(err, eb, sizeof(eb)));
        event_log_write("ota", "Boot-fail counter write failed (%s)",
                        lamp_err_str(err, eb, sizeof(eb)));
        return false;
    }
    err = nvs_commit(h);
    if (err != ESP_OK) {
        ESP_LOGW(BV_TAG, "Failed to commit boot-fail counter=%u (%s)",
                 (unsigned)value, lamp_err_str(err, eb, sizeof(eb)));
        event_log_write("ota", "Boot-fail counter commit failed (%s)",
                        lamp_err_str(err, eb, sizeof(eb)));
        return false;
    }
    return true;
}

/** Write NVS_KEY_BOOT_FAILS = value and commit. Best-effort, logged on error. */
static void boot_fails_set(uint8_t value)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGW(BV_TAG, "Cannot open NVS to write boot-fail counter=%u (%s)",
                 (unsigned)value, lamp_err_str(err, eb, sizeof(eb)));
        event_log_write("ota", "Cannot open NVS to write boot-fail counter (%s)",
                        lamp_err_str(err, eb, sizeof(eb)));
        return;
    }
    (void)boot_fails_write_handle(h, value);
    nvs_close(h);
}

/**
 * Running image state, or ESP_OTA_IMG_UNDEFINED when there is no otadata
 * entry for it (factory boot, or a bootloader without rollback support).
 */
static esp_ota_img_states_t running_image_state(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (running == NULL ||
        esp_ota_get_state_partition(running, &state) != ESP_OK) {
        return ESP_OTA_IMG_UNDEFINED;
    }
    return state;
}

/**
 * D9.2 factory fallback: erase otadata (next boot → factory/portal, NVS
 * preserved) and restart. The counter is cleared ONLY if the erase
 * succeeded — a failed or impossible erase leaves it >= the limit so the
 * next un-validated boot retries the fallback instead of proceeding.
 * Never returns on target.
 */
static void trigger_factory_fallback(uint8_t fails)
{
    ESP_LOGE(BV_TAG,
             "Boot validation failed %u times — falling back to setup portal",
             (unsigned)fails);
    /* One persistent line where the full logger (event_log_lite.c) is
     * linked. Its RAM ring does not survive esp_restart(), so on this
     * path the durable diagnostics are the serial log above — see the
     * BUG-254 observation note in the implementation plan. */
    event_log_write("ota",
                    "Boot validation failed %u times — erasing otadata, "
                    "falling back to setup portal (NVS preserved)",
                    (unsigned)fails);

    bool erased = false;
    const esp_partition_t *otadata = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    if (otadata == NULL) {
        ESP_LOGE(BV_TAG, "otadata partition not found — cannot fall back; "
                         "restarting (will retry next un-validated boot)");
    } else if (esp_partition_erase_range(otadata, 0, otadata->size) != ESP_OK) {
        ESP_LOGE(BV_TAG, "otadata erase failed — restarting "
                         "(will retry next un-validated boot)");
    } else {
        erased = true;
    }

    if (erased) {
        /* Strikes are consumed by the completed fallback — the next OTA
         * attempt gets a fresh 3 episodes. */
        boot_fails_set(0);
    }

    vTaskDelay(pdMS_TO_TICKS(100));     /* let the serial line flush */
    esp_restart();
}

/* ---------------------------------------------------------------------- */

bool lamp_boot_validate_early(void)
{
    if (running_image_state() != ESP_OTA_IMG_PENDING_VERIFY) {
        /* VALID / UNDEFINED / factory: the counter is armed ONLY during
         * the validation window (D9.2). Power-cycling a healthy lamp must
         * never march it toward the portal. */
        return false;
    }

    uint8_t fails = 0;
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGW(BV_TAG, "Cannot open NVS — boot-fail counter skipped (%s)",
                 lamp_err_str(err, eb, sizeof(eb)));
        event_log_write("ota", "Cannot open NVS for boot-fail counter (%s)",
                        lamp_err_str(err, eb, sizeof(eb)));
        return false;
    }
    err = nvs_get_u8(h, NVS_KEY_BOOT_FAILS, &fails);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        fails = 0;              /* absent key (fresh / pre-BUG-140 NVS) = 0 */
    } else if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGW(BV_TAG, "Failed to read boot-fail counter (%s) — assuming 0",
                 lamp_err_str(err, eb, sizeof(eb)));
        event_log_write("ota", "Boot-fail counter read failed (%s) - assuming 0",
                        lamp_err_str(err, eb, sizeof(eb)));
        fails = 0;
    }

    /* Check BEFORE incrementing: the limit is judged on completed failed
     * episodes, so the current boot always gets its own validation chance.
     * (>= not ==: a counter left at/above the limit — e.g. a power cut
     * mid-fallback before the erase — retries the fallback here rather
     * than incrementing past it.) */
    if (fails >= LAMP_BOOT_FAIL_LIMIT) {
        nvs_close(h);
        trigger_factory_fallback(fails);
        return true;    /* not reached on target; observable in host tests */
    }

    fails++;
    bool stored = boot_fails_write_handle(h, fails);
    nvs_close(h);

    /* Only emit the episode line once the strike is committed to flash; a
     * failed write already logged the error and must not claim persistence. */
    if (stored) {
        ESP_LOGW(BV_TAG, "Un-validated image boot — validation episode %u/%u",
                 (unsigned)fails, (unsigned)LAMP_BOOT_FAIL_LIMIT);
    } else {
        ESP_LOGE(BV_TAG,
                 "Un-validated image boot — strike %u/%u not persisted",
                 (unsigned)fails, (unsigned)LAMP_BOOT_FAIL_LIMIT);
    }
    return false;
}

/* ---------------------------------------------------------------------- */

/**
 * Dedicated low-priority validation task: sleep out the 30 s window, do
 * the mark/clear work, exit. A task (rather than an esp_timer one-shot)
 * keeps the NVS/flash writes and their mutexes out of the shared esp_timer
 * callback task and gives the work its own measured stack.
 */
static void boot_validate_task(void *arg)
{
    (void)arg;

    vTaskDelay(pdMS_TO_TICKS(LAMP_BOOT_VALIDATE_WINDOW_MS));

    if (running_image_state() == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        if (err == ESP_OK) {
            event_log_write("ota", "Boot validated — image marked good");
        } else {
            /* BUG-343: this means the bootloader rolls back on the next
             * boot — it must reach the persistent log, not just serial. */
            char eb[LAMP_ERR_STR_LEN];
            ESP_LOGW(BV_TAG, "mark_app_valid failed: %s",
                     lamp_err_str(err, eb, sizeof(eb)));
            event_log_write("ota", "Boot validation could not mark image "
                            "good (%s) - bootloader will roll back on next boot",
                            lamp_err_str(err, eb, sizeof(eb)));
        }
    } else {
        /* Serially-flashed (UNDEFINED) or already VALID (e.g. ESPHome's
         * safe_mode marked first): nothing to mark — still clear below. */
        ESP_LOGD(BV_TAG,
                 "30 s crash-free, image not pending verify — counter clear only");
    }

    boot_fails_set(0);
    vTaskDelete(NULL);
}

esp_err_t lamp_boot_validate_start(void)
{
    BaseType_t ok = xTaskCreate(boot_validate_task, "boot_validate",
                                4096, NULL, tskIDLE_PRIORITY + 1, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(BV_TAG, "Failed to create boot_validate task");
        return ESP_FAIL;
    }
    return ESP_OK;
}
