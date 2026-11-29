// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Preset Manager
 *
 * Stores presets as individual JSON files on the LittleFS partition:
 *   /littlefs/preset_01.json ... /littlefs/preset_16.json
 *
 * JSON format:
 *   { "name": "...", "effect": 0, "speed": 80, "intensity": 255,
 *     "color1": [r,g,b,w], "color2": [r,g,b,w], "brightness": 255 }
 */

#include "preset_manager.h"
#include "effects_engine.h"

#if __has_include("esp_littlefs.h")
#include "esp_log.h"
#include "esp_vfs.h"
#include "esp_littlefs.h"
#include "cJSON.h"
#include "event_log.h"
#include "lamp_err_str.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>

static const char *TAG = "preset_mgr";
static const char *MOUNT_POINT = "/littlefs";
/* SH-08: save/load/delete share one scratch file per slot, and the HTTP
 * server, USB API and Zigbee task can all reach them. Created once in
 * preset_manager_init(), before any of those tasks exist; held only around
 * file I/O, never across a call into another module. */
static SemaphoreHandle_t s_preset_mutex = NULL;

static void preset_lock(void)
{
    if (s_preset_mutex != NULL) {
        xSemaphoreTake(s_preset_mutex, portMAX_DELAY);
    }
}

static void preset_unlock(void)
{
    if (s_preset_mutex != NULL) {
        xSemaphoreGive(s_preset_mutex);
    }
}

/* =========================================================================
 * LittleFS mount
 * ========================================================================= */

static esp_err_t mount_littlefs(void)
{
    /* Check if another component (e.g. event_log) already mounted this
     * partition.  Calling esp_vfs_littlefs_register() a second time on
     * the same partition corrupts the driver's internal semaphore and
     * causes a crash on the next VFS operation. */
    if (esp_littlefs_mounted("littlefs")) {
        ESP_LOGI(TAG, "LittleFS already mounted");
        return ESP_OK;
    }

    esp_vfs_littlefs_conf_t conf = {
        .base_path              = MOUNT_POINT,
        .partition_label        = "littlefs",
        .format_if_mount_failed = true,
        .dont_mount             = false,
    };

    esp_err_t ret = esp_vfs_littlefs_register(&conf);
    if (ret != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGE(TAG, "Failed to mount LittleFS: %s", lamp_err_str(ret, eb, sizeof(eb)));
        return ret;
    }

    size_t total = 0, used = 0;
    esp_littlefs_info("littlefs", &total, &used);
    ESP_LOGI(TAG, "LittleFS mounted — %u / %u bytes used", (unsigned int)used, (unsigned int)total);

    return ESP_OK;
}

/* =========================================================================
 * File path helper
 * ========================================================================= */

static void slot_path(uint8_t slot, char *buf, size_t buf_size)
{
    snprintf(buf, buf_size, "%s/preset_%02d.json", MOUNT_POINT, slot);
}

/* Scratch path for the write-then-rename in preset_manager_save (BUG-236). */
static void slot_tmp_path(uint8_t slot, char *buf, size_t buf_size)
{
    snprintf(buf, buf_size, "%s/preset_%02d.json.tmp", MOUNT_POINT, slot);
}

/* =========================================================================
 * JSON serialization
 * ========================================================================= */

static cJSON *preset_to_json(const char *name, const effects_state_t *st)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", name);
    cJSON_AddNumberToObject(root, "effect", st->effect);
    cJSON_AddNumberToObject(root, "speed", st->speed);
    cJSON_AddNumberToObject(root, "intensity", st->intensity);
    cJSON_AddNumberToObject(root, "brightness", st->brightness);
    cJSON_AddNumberToObject(root, "ww_boost", st->ww_boost);

    cJSON *c1 = cJSON_CreateArray();
    cJSON_AddItemToArray(c1, cJSON_CreateNumber(st->color1.r));
    cJSON_AddItemToArray(c1, cJSON_CreateNumber(st->color1.g));
    cJSON_AddItemToArray(c1, cJSON_CreateNumber(st->color1.b));
    cJSON_AddItemToArray(c1, cJSON_CreateNumber(st->color1.w));
    cJSON_AddItemToObject(root, "color1", c1);

    cJSON *c2 = cJSON_CreateArray();
    cJSON_AddItemToArray(c2, cJSON_CreateNumber(st->color2.r));
    cJSON_AddItemToArray(c2, cJSON_CreateNumber(st->color2.g));
    cJSON_AddItemToArray(c2, cJSON_CreateNumber(st->color2.b));
    cJSON_AddItemToArray(c2, cJSON_CreateNumber(st->color2.w));
    cJSON_AddItemToObject(root, "color2", c2);

    return root;
}

static bool json_to_preset(const cJSON *root, preset_t *out)
{
    cJSON *name_item = cJSON_GetObjectItem(root, "name");
    if (!cJSON_IsString(name_item)) return false;
    strncpy(out->name, name_item->valuestring, PRESET_NAME_MAX - 1);
    out->name[PRESET_NAME_MAX - 1] = '\0';

    cJSON *item;

    item = cJSON_GetObjectItem(root, "effect");
    if (cJSON_IsNumber(item)) {
        if (item->valueint < 0 || item->valueint >= EFFECT_VISIBLE_COUNT) {
            return false;
        }
        out->state.effect = (effect_id_t)item->valueint;
    }

    item = cJSON_GetObjectItem(root, "speed");
    if (cJSON_IsNumber(item)) out->state.speed = (uint8_t)item->valueint;

    item = cJSON_GetObjectItem(root, "intensity");
    if (cJSON_IsNumber(item)) out->state.intensity = (uint8_t)item->valueint;

    item = cJSON_GetObjectItem(root, "brightness");
    if (cJSON_IsNumber(item)) out->state.brightness = (uint8_t)item->valueint;

    item = cJSON_GetObjectItem(root, "ww_boost");
    if (cJSON_IsNumber(item) && item->valueint >= 0 && item->valueint < WW_BOOST_COUNT) {
        out->state.ww_boost = (ww_boost_level_t)item->valueint;
    } else {
        out->state.ww_boost = WW_BOOST_OFF;
    }

    cJSON *c1 = cJSON_GetObjectItem(root, "color1");
    if (cJSON_IsArray(c1) && cJSON_GetArraySize(c1) == 4) {
        out->state.color1.r = (uint8_t)cJSON_GetArrayItem(c1, 0)->valueint;
        out->state.color1.g = (uint8_t)cJSON_GetArrayItem(c1, 1)->valueint;
        out->state.color1.b = (uint8_t)cJSON_GetArrayItem(c1, 2)->valueint;
        out->state.color1.w = (uint8_t)cJSON_GetArrayItem(c1, 3)->valueint;
    }

    cJSON *c2 = cJSON_GetObjectItem(root, "color2");
    if (cJSON_IsArray(c2) && cJSON_GetArraySize(c2) == 4) {
        out->state.color2.r = (uint8_t)cJSON_GetArrayItem(c2, 0)->valueint;
        out->state.color2.g = (uint8_t)cJSON_GetArrayItem(c2, 1)->valueint;
        out->state.color2.b = (uint8_t)cJSON_GetArrayItem(c2, 2)->valueint;
        out->state.color2.w = (uint8_t)cJSON_GetArrayItem(c2, 3)->valueint;
    }

    out->state.on = true;  /* Presets are always "on" when activated */
    out->occupied = true;

    return true;
}

/* =========================================================================
 * Factory Default Presets (§3.4.1)
 * ========================================================================= */

static const struct {
    const char     *name;
    effects_state_t state;
} factory_presets[] = {
    /* 1: Warm White — solid warm white at 100% */
    { "Warm White",  { .on = true, .effect = EFFECT_SOLID,       .speed = 0,   .intensity = 128,
                       .color1 = {0,0,0,255}, .color2 = {0,0,0,0}, .brightness = 255 } },
    /* 2: Breathing — slow warm white pulse */
    { "Breathing",   { .on = true, .effect = EFFECT_BREATHING,   .speed = 106, .intensity = 173,
                       .color1 = {0,0,0,255}, .color2 = {0,0,0,0}, .brightness = 255 } },
    /* 3: Color Cycle — rainbow hue rotation */
    { "Color Cycle", { .on = true, .effect = EFFECT_COLOR_CYCLE, .speed = 106, .intensity = 173,
                       .color1 = {0,0,0,0},   .color2 = {0,0,0,0}, .brightness = 255 } },
    /* 4: Sparkle — random twinkle */
    { "Sparkle",     { .on = true, .effect = EFFECT_SPARKLE,     .speed = 188, .intensity = 68,
                       .color1 = {0,0,0,255}, .color2 = {0,0,0,0}, .brightness = 255 } },
    /* 5: Candle — deep orange ember glow */
    { "Candle",      { .on = true, .effect = EFFECT_CANDLE,      .speed = 200, .intensity = 197,
                       .color1 = {0,0,0,0},   .color2 = {0,0,0,0}, .brightness = 255 } },
    /* 6: Alert — notification flash (default red) */
    { "Alert",       { .on = true, .effect = EFFECT_ALERT,       .speed = 90,  .intensity = 180,
                       .color1 = {255,0,0,0}, .color2 = {0,0,0,0}, .brightness = 255 } },
};

#define NUM_FACTORY_PRESETS (sizeof(factory_presets) / sizeof(factory_presets[0]))

/* =========================================================================
 * Public API
 * ========================================================================= */

esp_err_t preset_manager_init(void)
{
    if (s_preset_mutex == NULL) {
        s_preset_mutex = xSemaphoreCreateMutex();
        if (s_preset_mutex == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }

    esp_err_t ret = mount_littlefs();
    if (ret != ESP_OK) {
        return ret;
    }

    /* Restore any factory preset that cannot actually be LOADED (BUG-236).
     *
     * This used to ask stat() whether the file existed, which a zero-length
     * or truncated file answers "yes" to — so the self-heal never fired and
     * the slot stayed unusable for the life of the filesystem. That is what
     * made ZB-33 look like an intermittent colour-mode bug: recalls of the
     * affected scene were being dropped outright, on whichever board happened
     * to carry a damaged slot.
     *
     * Loading it is the only honest test of "usable", and it costs one small
     * JSON parse per slot at boot. A slot that loads is left ALONE — a user's
     * customisations are not factory defaults to be reset on every boot.
     *
     * A slot that is simply MISSING is not damage (BUG-360). A factory-fresh
     * lamp has no preset files at all, and logging six "was NOT_FOUND —
     * restored" lines on its first boot made a normal install read like six
     * corrupted files. Missing slots are created quietly and summarised in
     * one line after the loop; the per-slot restore line is kept for a file
     * that exists but cannot be loaded, which is the BUG-236 case. */
    int created = 0;
    for (int i = 0; i < (int)NUM_FACTORY_PRESETS; i++) {
        uint8_t slot = (uint8_t)(i + 1);

        /* Sweep any scratch file an interrupted save left behind. Check
         * first: unlinking a file that is not there is harmless but makes
         * esp_littlefs log a "Failed to unlink" line per slot on every boot,
         * which is noise in exactly the logs used to diagnose this class of
         * bug. */
        char tmp[64];
        struct stat tmp_st;
        slot_tmp_path(slot, tmp, sizeof(tmp));
        if (stat(tmp, &tmp_st) == 0) {
            ESP_LOGW(TAG, "Removing stale scratch file for slot %d", slot);
            unlink(tmp);
        }

        preset_t probe;
        esp_err_t status = preset_manager_load(slot, &probe);
        if (status == ESP_OK) {
            continue;
        }

        char eb1[LAMP_ERR_STR_LEN], eb2[LAMP_ERR_STR_LEN];
        if (status == ESP_ERR_NOT_FOUND) {
            esp_err_t saved = preset_manager_save(slot, factory_presets[i].name,
                                                  &factory_presets[i].state);
            if (saved == ESP_OK) {
                created++;
            } else {
                ESP_LOGE(TAG, "Could not restore preset %d: %s",
                         slot, lamp_err_str(saved, eb2, sizeof(eb2)));
                event_log_write("preset", "Slot %d (%s) could not be created: %s",
                                slot, factory_presets[i].name,
                                lamp_err_str(saved, eb2, sizeof(eb2)));
            }
            continue;
        }

        ESP_LOGW(TAG, "Factory default preset %d (%s) unusable (%s). Restoring...",
                 slot, factory_presets[i].name, lamp_err_str(status, eb1, sizeof(eb1)));
        esp_err_t saved = preset_manager_save(slot, factory_presets[i].name,
                                              &factory_presets[i].state);
        if (saved != ESP_OK) {
            ESP_LOGE(TAG, "Could not restore preset %d: %s",
                     slot, lamp_err_str(saved, eb2, sizeof(eb2)));
        }
        /* Record it. A restore happens ~470 ms into boot, and on USB-JTAG the
         * host's serial capture is dark across the re-enumeration that follows
         * a reset — the same blackout that cost BUG-248 its evidence. The
         * event log persists through its file sink (BUG-289) and can be read
         * back with DUMP_LOG, which is enough for ZB-62 to prove the
         * self-heal ran without racing the boot window.
         * (Requires event_log_init() to run before this — see zigbee app_main,
         * where it did not until BUG-236.) */
        event_log_write("preset", "Slot %d (%s) was %s — restored: %s",
                        slot, factory_presets[i].name,
                        lamp_err_str(status, eb1, sizeof(eb1)),
                        saved == ESP_OK ? "OK"
                                        : lamp_err_str(saved, eb2, sizeof(eb2)));
    }

    if (created > 0) {
        ESP_LOGI(TAG, "Factory presets created (%d)", created);
        event_log_write("preset", "Factory presets created (%d)", created);
    }

    ESP_LOGI(TAG, "Preset manager initialized");
    return ESP_OK;
}


esp_err_t preset_manager_save(uint8_t slot, const char *name, const effects_state_t *state)
{
    if (slot < 1 || slot > PRESET_MAX_SLOTS || !name || !state) {
        return ESP_ERR_INVALID_ARG;
    }
    /* SH-08: the loader rejects EFFECT_RAW (its pixels belong to the host and
     * are not stored), so saving one would report success and then leave a
     * slot that never lists and, for slots 1-6, is replaced by the factory
     * preset at the next boot. Refuse it here instead. */
    if ((unsigned)state->effect >= EFFECT_VISIBLE_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }

    char path[48];
    char tmp[64];
    slot_path(slot, path, sizeof(path));
    slot_tmp_path(slot, tmp, sizeof(tmp));

    cJSON *json = preset_to_json(name, state);
    char *json_str = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);

    if (!json_str) {
        return ESP_ERR_NO_MEM;
    }

    preset_lock();

    /* BUG-236: write-then-rename, because fopen(path, "w") TRUNCATES FIRST.
     * A reset between that truncate and the data reaching flash left a
     * zero-length preset — which loads as ESP_ERR_INVALID_SIZE, fails every
     * Scene recall for that slot, and (before the init fix below) stayed
     * broken forever. Renaming over the live file means an interrupted save
     * leaves the PREVIOUS good preset in place instead of a stump.
     *
     * Every step is checked. The old code logged "saved" unconditionally,
     * which is the other half of why a torn write went unnoticed. */
    FILE *f = fopen(tmp, "w");
    if (!f) {
        ESP_LOGE(TAG, "Failed to open %s for writing: %s", tmp, strerror(errno));
        free(json_str);
        preset_unlock();
        return ESP_FAIL;
    }

    bool ok = (fputs(json_str, f) >= 0);
    if (ok) {
        /* Get the bytes out of stdio and down to the filesystem before the
         * rename — a rename that beats the data to flash would recreate the
         * very window this is here to close. */
        ok = (fflush(f) == 0);
    }
    if (ok) {
        (void)fsync(fileno(f));
    }
    if (fclose(f) != 0) {
        ok = false;
    }
    free(json_str);

    if (!ok) {
        ESP_LOGE(TAG, "Failed to write preset slot %d: %s", slot, strerror(errno));
        unlink(tmp);
        preset_unlock();
        return ESP_FAIL;
    }

    if (rename(tmp, path) != 0) {
        ESP_LOGE(TAG, "Failed to commit preset slot %d: %s", slot, strerror(errno));
        unlink(tmp);
        preset_unlock();
        return ESP_FAIL;
    }

    preset_unlock();
    ESP_LOGI(TAG, "Preset '%s' saved to slot %d", name, slot);
    return ESP_OK;
}

esp_err_t preset_manager_load(uint8_t slot, preset_t *out_preset)
{
    if (slot < 1 || slot > PRESET_MAX_SLOTS || !out_preset) {
        return ESP_ERR_INVALID_ARG;
    }

    char path[48];
    slot_path(slot, path, sizeof(path));

    preset_lock();

    FILE *f = fopen(path, "r");
    if (!f) {
        preset_unlock();
        return ESP_ERR_NOT_FOUND;
    }

    fseek(f, 0, SEEK_END);
    long fsize = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (fsize <= 0 || fsize > 1024) {
        fclose(f);
        preset_unlock();
        return ESP_ERR_INVALID_SIZE;
    }

    char *buf = malloc((size_t)fsize + 1);
    if (!buf) {
        fclose(f);
        preset_unlock();
        return ESP_ERR_NO_MEM;
    }

    size_t read_bytes = fread(buf, 1, (size_t)fsize, f);
    fclose(f);
    preset_unlock();

    if (read_bytes != (size_t)fsize) {
        ESP_LOGE(TAG, "Short read on preset file %s (%u / %ld bytes)",
                 path, (unsigned int)read_bytes, fsize);
        free(buf);
        return ESP_FAIL;
    }
    buf[fsize] = '\0';

    cJSON *json = cJSON_Parse(buf);
    free(buf);

    if (!json) {
        ESP_LOGE(TAG, "Failed to parse preset file: %s", path);
        return ESP_FAIL;
    }

    memset(out_preset, 0, sizeof(preset_t));
    bool ok = json_to_preset(json, out_preset);
    cJSON_Delete(json);

    return ok ? ESP_OK : ESP_FAIL;
}

#if CONFIG_SMARTLAMP_TEST_API
esp_err_t preset_manager_truncate_for_test(uint8_t slot)
{
    if (slot < 1 || slot > PRESET_MAX_SLOTS) {
        return ESP_ERR_INVALID_ARG;
    }

    /* Reproduce the torn write exactly: open for writing (which truncates)
     * and close without writing anything. This is the state BUG-236 found on
     * a bench board — a file that exists, passes stat(), and loads as
     * ESP_ERR_INVALID_SIZE. */
    char path[48];
    slot_path(slot, path, sizeof(path));
    FILE *f = fopen(path, "w");
    if (!f) {
        return ESP_FAIL;
    }
    fclose(f);
    ESP_LOGW(TAG, "TEST: truncated preset slot %d to zero bytes", slot);
    return ESP_OK;
}
#endif

esp_err_t preset_manager_delete(uint8_t slot)
{
    if (slot < 1 || slot > PRESET_MAX_SLOTS) {
        return ESP_ERR_INVALID_ARG;
    }

    char path[48];
    slot_path(slot, path, sizeof(path));

    preset_lock();
    if (remove(path) != 0) {
        int err_no = errno;
        preset_unlock();
        if (err_no == ENOENT) {
            return ESP_ERR_NOT_FOUND;
        }
        ESP_LOGE(TAG, "Failed to delete %s: %s", path, strerror(err_no));
        return ESP_FAIL;
    }
    preset_unlock();

    ESP_LOGI(TAG, "Preset slot %d deleted", slot);
    return ESP_OK;
}

esp_err_t preset_manager_list(preset_t out_presets[PRESET_MAX_SLOTS], uint8_t *out_count)
{
    if (!out_presets || !out_count) {
        return ESP_ERR_INVALID_ARG;
    }

    *out_count = 0;
    memset(out_presets, 0, sizeof(preset_t) * PRESET_MAX_SLOTS);

    for (int i = 1; i <= PRESET_MAX_SLOTS; i++) {
        preset_t p;
        if (preset_manager_load(i, &p) == ESP_OK) {
            out_presets[i - 1] = p;
            (*out_count)++;
        }
    }

    return ESP_OK;
}

esp_err_t preset_manager_activate(uint8_t slot)
{
    preset_t p;
    esp_err_t ret = preset_manager_load(slot, &p);
    if (ret != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGE(TAG, "Cannot activate preset slot %d: %s", slot,
                 lamp_err_str(ret, eb, sizeof(eb)));
        return ret;
    }

    p.state.on = true;
    effects_engine_set_state(&p.state);
    ESP_LOGI(TAG, "Activated preset '%s' (slot %d)", p.name, slot);

    return ESP_OK;
}
#endif /* __has_include("esp_littlefs.h") */
