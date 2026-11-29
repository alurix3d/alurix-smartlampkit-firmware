// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Preset Manager
 *
 * Manages up to 16 named presets stored as individual JSON files
 * on the LittleFS partition. Factory default presets are populated
 * on first boot (§3.4.1).
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "effects_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PRESET_MAX_SLOTS   16
#define PRESET_NAME_MAX    32

typedef struct {
    char            name[PRESET_NAME_MAX];
    bool            occupied;    /**< true if this slot has a saved preset */
    effects_state_t state;       /**< Full effect state for this preset   */
} preset_t;

/**
 * Initialize the preset manager: mount LittleFS and load index.
 * On first boot (no presets exist), populates factory defaults.
 * Must be called after NVS init.
 */
esp_err_t preset_manager_init(void);

/**
 * Save a preset to a slot (1-indexed: 1..PRESET_MAX_SLOTS).
 * @param slot  Slot number (1-based)
 * @param name  Human-readable name (max PRESET_NAME_MAX chars)
 * @param state The effect state to save
 */
esp_err_t preset_manager_save(uint8_t slot, const char *name, const effects_state_t *state);

/**
 * Load a preset from a slot. Returns ESP_ERR_NOT_FOUND if slot is empty.
 * @param slot       Slot number (1-based)
 * @param out_preset Output: populated preset data
 */
esp_err_t preset_manager_load(uint8_t slot, preset_t *out_preset);

/**
 * Delete a preset from a slot.
 * @param slot Slot number (1-based)
 */
esp_err_t preset_manager_delete(uint8_t slot);

/**
 * Truncate one preset slot to zero bytes (BUG-236, test-API builds only).
 *
 * DEFINED ONLY when CONFIG_SMARTLAMP_TEST_API=y. Reproduces the torn write
 * that made a slot exist, pass stat(), and fail to load — so ZB-62 can prove
 * the self-heal in preset_manager_init() works, instead of waiting for the
 * ~4%-per-run flake it used to present as.
 */
esp_err_t preset_manager_truncate_for_test(uint8_t slot);

/**
 * List all preset slots.
 * @param out_presets  Array of PRESET_MAX_SLOTS entries to populate
 * @param out_count    Number of occupied slots
 */
esp_err_t preset_manager_list(preset_t out_presets[PRESET_MAX_SLOTS], uint8_t *out_count);

/**
 * Activate a preset: load it from the slot and apply it to the effects engine.
 * @param slot Slot number (1-based)
 */
esp_err_t preset_manager_activate(uint8_t slot);

#ifdef __cplusplus
}
#endif
