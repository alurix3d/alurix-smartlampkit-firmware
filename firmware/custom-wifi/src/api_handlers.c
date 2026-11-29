// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — REST API core functions
 *
 * JSON in, JSON out. Every function here is transport-neutral (BUG-157): it
 * receives the already-parsed request body and returns an HTTP status code,
 * leaving the response in api_out_t. api_http.c serves them over HTTP and
 * usb_api.c over USB Serial, both through api_routes[] in api_core.c.
 *
 * The body is owned by the transport — never delete it here.
 *
 * All handlers read/write through the effects engine API.
 */

#include "api_handlers.h"
#include "api_validate.h"
#include "effects_engine.h"
#include "preset_manager.h"
#include "thermal_manager.h"
#include "notification_manager.h"
#include "color_math.h"
#include "lamp_gpio.h"
#include "lamp_nvs.h"
#include "lamp_boot_power.h"
#include "lamp_device_name.h"
#include "lamp_err_str.h"
#include "event_log.h"
#include "status_led.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_wifi.h"
#include "esp_system.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "nvs.h"
#include "esp_partition.h"
#include "esp_ota_ops.h"
#include "lamp_reset.h"
#include "api_flash_used.h"
#include "cJSON.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "api";

/* =========================================================================
 * Helpers
 * ========================================================================= */

/** Add an RGBW color array to a cJSON object. */
static void json_add_color(cJSON *parent, const char *key, const rgbw_color_t *c)
{
    cJSON *arr = cJSON_CreateArray();
    cJSON_AddItemToArray(arr, cJSON_CreateNumber(c->r));
    cJSON_AddItemToArray(arr, cJSON_CreateNumber(c->g));
    cJSON_AddItemToArray(arr, cJSON_CreateNumber(c->b));
    cJSON_AddItemToArray(arr, cJSON_CreateNumber(c->w));
    cJSON_AddItemToObject(parent, key, arr);
}

/** Parse an RGBW color array [r,g,b,w] from cJSON. Returns true on success. */
static bool json_parse_color(const cJSON *arr, rgbw_color_t *out)
{
    return api_parse_rgbw(arr, out);
}

/* Clamp an integer to [min, max]. */
static inline int clamp_int(int val, int min_val, int max_val)
{
    if (val < min_val) return min_val;
    if (val > max_val) return max_val;
    return val;
}

/** cJSON_GetObjectItem() without the non-const parameter. */
static inline cJSON *item(const cJSON *obj, const char *key)
{
    return cJSON_GetObjectItem((cJSON *)obj, key);
}

/** The slot number in /api/presets/<slot>[/...]. 0 when absent or unparsable. */
static int preset_slot_from_path(const char *path)
{
    static const char PREFIX[] = "/api/presets/";
    if (path == NULL || strncmp(path, PREFIX, sizeof(PREFIX) - 1) != 0) {
        return 0;
    }
    return atoi(path + sizeof(PREFIX) - 1);
}

/* =========================================================================
 * GET /api/state
 * ========================================================================= */

int api_core_get_state(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    effects_state_t st;
    effects_engine_get_state(&st);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "on", st.on);
    cJSON_AddNumberToObject(root, "effect", st.effect);
    cJSON_AddStringToObject(root, "effect_name", effects_engine_effect_name(st.effect));
    cJSON_AddNumberToObject(root, "speed", st.speed);
    cJSON_AddNumberToObject(root, "intensity", st.intensity);
    cJSON_AddNumberToObject(root, "brightness", st.brightness);
    /* Inferred color mode — UI hint, not persisted. The rule itself lives in the shared
     * color_math library (§3.2.1 Point 2) so every firmware infers the same mode, and so
     * it is covered by host tests rather than only by on-device acceptance tests. */
    if (color_math_is_white_mode(&st.color1, st.mireds)) {
        /* Recover a usable temperature for white-only states that carry no stored mireds,
         * so the UI's slider and Kelvin readout land somewhere truthful rather than at 0. */
        uint16_t mireds = (st.mireds > 0) ? st.mireds : color_math_rgbw_to_mired(&st.color1);
        cJSON_AddStringToObject(root, "color_mode", "white");
        cJSON *white = cJSON_CreateObject();
        cJSON_AddNumberToObject(white, "mireds", mireds);
        cJSON_AddNumberToObject(white, "boost", st.ww_boost);
        cJSON_AddItemToObject(root, "white", white);
    } else {
        cJSON_AddStringToObject(root, "color_mode", "color");
    }

    /* Provide raw color object for backwards compatibility / advanced use */
    json_add_color(root, "color", &st.color1);

    out->json = root;
    return 200;
}

/* =========================================================================
 * POST /api/state  (partial update — only provided fields are changed)
 * ========================================================================= */

int api_core_post_state(const char *path, const cJSON *body, api_out_t *out)
{
    /* Read current state — we'll overlay changes on top */
    effects_state_t st;
    effects_engine_get_state(&st);
    const bool was_on = st.on;
    const int was_effect = (int)st.effect;

    /* Apply each field if present */
    cJSON *it;

    it = item(body, "on");
    if (cJSON_IsBool(it)) {
        st.on = cJSON_IsTrue(it);
    }

    it = item(body, "effect");
    if (cJSON_IsNumber(it)) {
        int v = it->valueint;
        if (v < 0 || v >= EFFECT_VISIBLE_COUNT) {
            out->err = "Invalid effect ID";
            return 400;
        }
        st.effect = (effect_id_t)v;
    }

    it = item(body, "speed");
    if (cJSON_IsNumber(it)) {
        st.speed = (uint8_t)clamp_int(it->valueint, 0, 255);
    }

    it = item(body, "intensity");
    if (cJSON_IsNumber(it)) {
        st.intensity = (uint8_t)clamp_int(it->valueint, 0, 255);
    }

    it = item(body, "brightness");
    if (cJSON_IsNumber(it)) {
        st.brightness = (uint8_t)clamp_int(it->valueint, 0, 255);
    }

    /* --- Mutually Exclusive Color / White --- */
    it = item(body, "white");
    if (it && cJSON_IsObject(it)) {
        cJSON *m = item(it, "mireds");
        cJSON *b = item(it, "boost");
        if (cJSON_IsNumber(m)) {
            st.mireds = (uint16_t)clamp_int(m->valueint, CT_MIRED_MIN, CT_MIRED_MAX);
            st.color1 = color_math_mired_to_rgbw(st.mireds);
        }
        /* Boost without mireds adjusts the white the lamp is already in; a
         * colour state keeps boost off (the STOMP PROTECTION below). */
        if (cJSON_IsNumber(b) && color_math_is_white_mode(&st.color1, st.mireds)) {
            st.ww_boost = (ww_boost_level_t)clamp_int(b->valueint, 0, WW_BOOST_COUNT - 1);
        }
        if (cJSON_IsNumber(m) || cJSON_IsNumber(b)) {
            ESP_LOGI(TAG, "Color temp via white object: %d mireds, %d boost", st.mireds, st.ww_boost);
        }
    } else {
        it = item(body, "color");
        if (it) {
            if (json_parse_color(it, &st.color1)) {
                st.mireds = 0;              /* Clear mireds to indicate color mode */
                st.ww_boost = WW_BOOST_OFF; /* STOMP PROTECTION: Disable boost for custom colors */
                ESP_LOGI(TAG, "Raw color object set. Boost disabled.");
            } else {
                out->err = "Invalid color format (expected [r,g,b,w])";
                return 400;
            }
        }
    }

    it = item(body, "color2");
    if (it) {
        if (!json_parse_color(it, &st.color2)) {
            out->err = "Invalid color2 format (expected [r,g,b,w])";
            return 400;
        }
    }

    /* Parse optional transition duration (milliseconds) */
    uint16_t transition_ms = 0;
    it = item(body, "transition");
    if (cJSON_IsNumber(it)) {
        int v = it->valueint;
        if (v > 0) {
            transition_ms = (uint16_t)clamp_int(v, 0, FX_TRANSITION_MAX_MS);
        }
    }

    /* Auto-turn-on: if the user sets any visual property (color, effect,
     * brightness, white) without explicitly setting "on", assume they
     * want the lamp on. This prevents the confusing state where a user
     * sends a color command and nothing happens because the lamp was off. */
    bool has_explicit_on = (item(body, "on") != NULL);
    bool has_visual_change = (item(body, "color") != NULL ||
                              item(body, "effect") != NULL ||
                              item(body, "brightness") != NULL ||
                              item(body, "white") != NULL);
    if (!has_explicit_on && has_visual_change && !st.on) {
        st.on = true;
        ESP_LOGI(TAG, "Auto-turning on lamp (visual property changed without explicit 'on')");
    }

    /* Enforce effect metadata (speed/intensity locked) */
    const effect_meta_t *meta = effects_engine_get_meta(st.effect);
    st.speed = meta->speed;
    st.intensity = meta->intensity;

    /* Apply the updated state — with transition if requested */
    if (transition_ms > 0) {
        effects_engine_set_state_with_transition(&st, transition_ms);
    } else {
        effects_engine_set_state(&st);
    }
    ESP_LOGD(TAG, "State updated via API — effect=%s, bri=%d, on=%d, transition=%ums",
             effects_engine_effect_name(st.effect), st.brightness, st.on, transition_ms);
    if (api_state_change_is_logged(was_on, was_effect, st.on, (int)st.effect)) {
        event_log_write("fx", "State changed: effect=%s bri=%d on=%d",
                        effects_engine_effect_name(st.effect), st.brightness, st.on);
    }

    /* Return the new full state */
    return api_core_get_state(path, NULL, out);
}

/* =========================================================================
 * GET /api/effects
 * ========================================================================= */

int api_core_get_effects(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    cJSON *root = cJSON_CreateObject();
    cJSON *effects = cJSON_CreateArray();

    /* Only list user-visible effects (excludes EFFECT_RAW) */
    for (int i = 0; i < EFFECT_VISIBLE_COUNT; i++) {
        cJSON *e = cJSON_CreateObject();
        cJSON_AddNumberToObject(e, "id", i);
        cJSON_AddStringToObject(e, "name", effects_engine_effect_name((effect_id_t)i));
        const effect_meta_t *meta = effects_engine_get_meta((effect_id_t)i);
        cJSON_AddNumberToObject(e, "speed", meta->speed);
        cJSON_AddNumberToObject(e, "intensity", meta->intensity);
        cJSON_AddBoolToObject(e, "color_user_settable", meta->color_user_settable);
        cJSON_AddItemToArray(effects, e);
    }

    cJSON_AddItemToObject(root, "effects", effects);
    cJSON_AddNumberToObject(root, "count", EFFECT_VISIBLE_COUNT);

    out->json = root;
    return 200;
}

/* =========================================================================
 * GET /api/info
 * ========================================================================= */

cJSON *api_core_thermal_json(void)
{
    cJSON *thermal = cJSON_CreateObject();
    float temp = thermal_manager_get_temp();
    if (isnan(temp) || thermal_manager_is_faulted()) {
        cJSON_AddStringToObject(thermal, "status", "fault");
        cJSON_AddNullToObject(thermal, "temp_c");
    } else if (thermal_manager_is_throttling()) {
        cJSON_AddStringToObject(thermal, "status", "throttling");
        cJSON_AddNumberToObject(thermal, "temp_c", (double)temp);
    } else {
        cJSON_AddStringToObject(thermal, "status", "ok");
        cJSON_AddNumberToObject(thermal, "temp_c", (double)temp);
    }
    cJSON_AddNumberToObject(thermal, "cap_pct", thermal_manager_get_cap_pct());
    return thermal;
}

int api_core_get_info(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    cJSON *root = cJSON_CreateObject();

    /* Firmware version */
/* BUG-6: Use the git-derived FIRMWARE_VERSION macro (set by set_version.py)
 * instead of esp_app_get_description()->version which returns the static
 * CMakeLists.txt project version string ("0.0.0-dev"). */
#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "unknown"
#endif
    cJSON_AddStringToObject(root, "firmware_version", FIRMWARE_VERSION);
    const esp_app_desc_t *app_desc = esp_app_get_description();
    cJSON_AddStringToObject(root, "firmware_date", app_desc->date);
    cJSON_AddStringToObject(root, "firmware_time", app_desc->time);
    cJSON_AddStringToObject(root, "idf_version", app_desc->idf_ver);

    /* Uptime */
    int64_t uptime_us = esp_timer_get_time();
    cJSON_AddNumberToObject(root, "uptime_seconds", (double)(uptime_us / 1000000));

    /* Memory */
    cJSON_AddNumberToObject(root, "free_heap", (double)esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "min_free_heap", (double)esp_get_minimum_free_heap_size());

    /* MAC address */
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    cJSON_AddStringToObject(root, "mac", mac_str);

    /* Wi-Fi info */
    wifi_ap_record_t ap_info;
    if (esp_wifi_sta_get_ap_info(&ap_info) == ESP_OK) {
        cJSON_AddStringToObject(root, "wifi_ssid", (char *)ap_info.ssid);
        cJSON_AddNumberToObject(root, "wifi_rssi", ap_info.rssi);
        cJSON_AddNumberToObject(root, "wifi_channel", ap_info.primary);
    }

    esp_netif_ip_info_t ip_info;
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif && esp_netif_get_ip_info(netif, &ip_info) == ESP_OK) {
        char ip_str[16];
        snprintf(ip_str, sizeof(ip_str), IPSTR, IP2STR(&ip_info.ip));
        cJSON_AddStringToObject(root, "ip", ip_str);
    }

    /* Hardware */
    cJSON_AddNumberToObject(root, "num_leds", LAMP_NUM_LEDS);

    /* Thermal */
    cJSON_AddItemToObject(root, "thermal", api_core_thermal_json());

        /* Flash Budget Metrics */
    const esp_partition_t *running_part = esp_ota_get_running_partition();
    if (running_part) {
        cJSON_AddNumberToObject(root, "flash_total_bytes", (double)running_part->size);
        cJSON_AddNumberToObject(root, "flash_used_bytes",
                                (double)api_flash_used_bytes(running_part));
    }

    /* BUG-26: a crash image is waiting in the coredump partition. Cached
     * at boot (api_coredump_boot_check), so this costs nothing per poll. */
    cJSON_AddBoolToObject(root, "coredump", api_coredump_present());

    /* Boot Metrics */
    extern uint32_t g_boot_led_ts;
    extern uint32_t g_boot_wifi_ts;
    extern uint32_t g_boot_wifi_ready_ts;
    cJSON *boot = cJSON_CreateObject();
    cJSON_AddNumberToObject(boot, "led_init_ms", (double)g_boot_led_ts);
    cJSON_AddNumberToObject(boot, "wifi_start_ms", (double)g_boot_wifi_ts);
    cJSON_AddNumberToObject(boot, "wifi_ready_ms", (double)g_boot_wifi_ready_ts);
    cJSON_AddItemToObject(root, "boot_metrics", boot);

    /* API capabilities — self-describing for client feature detection */
    cJSON *caps = cJSON_CreateObject();
    cJSON_AddBoolToObject(caps, "pixels", true);
    cJSON_AddBoolToObject(caps, "notifications", true);
    cJSON_AddBoolToObject(caps, "transitions", true);
    cJSON_AddNumberToObject(caps, "max_notifications", NOTIFY_MAX_SLOTS);
    cJSON_AddNumberToObject(caps, "max_transition_ms", FX_TRANSITION_MAX_MS);
    cJSON_AddNumberToObject(caps, "max_notification_duration_ms", NOTIFY_MAX_DURATION_MS);
#if CONFIG_SMARTLAMP_ENABLE_USB_API
    /* BUG-157 Q4: the envelope version, not a boolean — envelope changes are
     * additive, and a breaking one bumps this. Reported on both transports so
     * a client can feature-detect before choosing one. */
    cJSON_AddNumberToObject(caps, "usb_api", 1);
#endif
    cJSON_AddItemToObject(root, "capabilities", caps);

    /* Status LED pattern (§8) */
    {
        static const char *led_pattern_names[] = {
            "off", "solid", "slow_blink", "fast_blink", "double_flash"
        };
        status_led_pattern_t pat = status_led_get_pattern();
        if (pat < sizeof(led_pattern_names) / sizeof(led_pattern_names[0])) {
            cJSON_AddStringToObject(root, "status_led", led_pattern_names[pat]);
        } else {
            cJSON_AddStringToObject(root, "status_led", "unknown");
        }
    }

    out->json = root;
    return 200;
}

/* =========================================================================
 * GET /api/presets
 * ========================================================================= */

int api_core_get_presets(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    cJSON *root = cJSON_CreateObject();
    cJSON *presets = cJSON_CreateArray();

    preset_t all[PRESET_MAX_SLOTS];
    uint8_t count = 0;
    preset_manager_list(all, &count);

    for (int i = 0; i < PRESET_MAX_SLOTS; i++) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "slot", i + 1);
        cJSON_AddBoolToObject(p, "occupied", all[i].occupied);
        if (all[i].occupied) {
            cJSON_AddStringToObject(p, "name", all[i].name);
            cJSON_AddNumberToObject(p, "effect", all[i].state.effect);
            cJSON_AddStringToObject(p, "effect_name",
                effects_engine_effect_name(all[i].state.effect));
            cJSON_AddNumberToObject(p, "brightness", all[i].state.brightness);
        }
        cJSON_AddItemToArray(presets, p);
    }

    cJSON_AddItemToObject(root, "presets", presets);
    cJSON_AddNumberToObject(root, "count", count);
    cJSON_AddNumberToObject(root, "max_slots", PRESET_MAX_SLOTS);

    out->json = root;
    return 200;
}

/* =========================================================================
 * POST /api/presets/:slot/activate
 * ========================================================================= */

int api_core_activate_preset(const char *path, const cJSON *body, api_out_t *out)
{
    (void)body;

    int slot = preset_slot_from_path(path);
    if (slot < 1 || slot > PRESET_MAX_SLOTS) {
        out->err = "Invalid slot";
        return 400;
    }

    esp_err_t ret = preset_manager_activate(slot);
    if (ret == ESP_ERR_NOT_FOUND) {
        out->err = "Preset slot empty";
        return 404;
    }

    event_log_write("preset", "Activated preset %d", slot);

    cJSON *ok = cJSON_CreateObject();
    cJSON_AddStringToObject(ok, "status", "activated");
    cJSON_AddNumberToObject(ok, "slot", slot);
    out->json = ok;
    return 200;
}

/* =========================================================================
 * POST /api/presets/:slot  — Save preset
 * Expects: { "name": "...", <optional state fields> }
 * If no state fields, saves the current live state.
 * ========================================================================= */

int api_core_post_preset(const char *path, const cJSON *body, api_out_t *out)
{
    int slot = preset_slot_from_path(path);
    if (slot < 1 || slot > PRESET_MAX_SLOTS) {
        out->err = "Invalid slot (1-16)";
        return 400;
    }

    cJSON *name_item = item(body, "name");
    const char *name = (cJSON_IsString(name_item)) ? name_item->valuestring : "Unnamed";

    /* Use current engine state as baseline, override with any provided fields */
    effects_state_t st;
    effects_engine_get_state(&st);

    cJSON *it;
    it = item(body, "effect");
    if (cJSON_IsNumber(it)) {
        int v = it->valueint;
        if (v < 0 || v >= EFFECT_VISIBLE_COUNT) {
            out->err = "Invalid effect ID";
            return 400;
        }
        st.effect = (effect_id_t)v;
    }
    it = item(body, "speed");
    if (cJSON_IsNumber(it)) st.speed = (uint8_t)clamp_int(it->valueint, 0, 255);
    it = item(body, "intensity");
    if (cJSON_IsNumber(it)) st.intensity = (uint8_t)clamp_int(it->valueint, 0, 255);
    it = item(body, "brightness");
    if (cJSON_IsNumber(it)) st.brightness = (uint8_t)clamp_int(it->valueint, 0, 255);

    it = item(body, "color");
    if (it) {
        if (json_parse_color(it, &st.color1)) {
            st.mireds = 0;
            st.ww_boost = WW_BOOST_OFF;
        } else {
            out->err = "Invalid color format (expected [r,g,b,w])";
            return 400;
        }
    }
    it = item(body, "white");
    if (it && cJSON_IsObject(it)) {
        cJSON *m = item(it, "mireds");
        cJSON *b = item(it, "boost");
        if (cJSON_IsNumber(m)) {
            st.mireds = (uint16_t)clamp_int(m->valueint, CT_MIRED_MIN, CT_MIRED_MAX);
            st.color1 = color_math_mired_to_rgbw(st.mireds);
        }
        if (cJSON_IsNumber(b) && color_math_is_white_mode(&st.color1, st.mireds)) {
            st.ww_boost = (ww_boost_level_t)clamp_int(b->valueint, 0, WW_BOOST_COUNT - 1);
        }
    }
    it = item(body, "color2");
    if (it) {
        if (!json_parse_color(it, &st.color2)) {
            out->err = "Invalid color2 format (expected [r,g,b,w])";
            return 400;
        }
    }

    /* Same lock as POST /api/state: a preset cannot carry a speed or
     * intensity the effect does not use (CW-11). */
    const effect_meta_t *meta = effects_engine_get_meta(st.effect);
    st.speed = meta->speed;
    st.intensity = meta->intensity;

    esp_err_t ret = preset_manager_save(slot, name, &st);
    if (ret == ESP_ERR_INVALID_ARG) {
        /* SH-08: slot and name are checked above, so the only argument the
         * save can refuse is the effect: EFFECT_RAW, reached by saving with no
         * `effect` while /api/pixels is streaming, or by any `effect` the
         * parsing above lets through as EFFECT_RAW. The client's request, not
         * a server fault. */
        out->err = "Raw pixel mode cannot be saved as a preset";
        return 400;
    }
    if (ret != ESP_OK) {
        /* BUG-343: the literal stays (api_out_t contract); the code, which
         * used to vanish here, reaches the persistent log. */
        char eb[LAMP_ERR_STR_LEN];
        event_log_write("preset", "Save slot %d failed: %s", slot,
                        lamp_err_str(ret, eb, sizeof(eb)));
        out->err = "Failed to save preset";
        return 500;
    }

    cJSON *ok = cJSON_CreateObject();
    cJSON_AddStringToObject(ok, "status", "saved");
    cJSON_AddNumberToObject(ok, "slot", slot);
    cJSON_AddStringToObject(ok, "name", name);
    out->json = ok;
    return 200;
}

/* =========================================================================
 * DELETE /api/presets/:slot
 * ========================================================================= */

int api_core_delete_preset(const char *path, const cJSON *body, api_out_t *out)
{
    (void)body;

    int slot = preset_slot_from_path(path);
    if (slot < 1 || slot > PRESET_MAX_SLOTS) {
        out->err = "Invalid slot";
        return 400;
    }

    esp_err_t ret = preset_manager_delete(slot);
    if (ret == ESP_ERR_NOT_FOUND) {
        out->err = "Preset not found";
        return 404;
    }

    cJSON *ok = cJSON_CreateObject();
    cJSON_AddStringToObject(ok, "status", "deleted");
    cJSON_AddNumberToObject(ok, "slot", slot);
    out->json = ok;
    return 200;
}

/* =========================================================================
 * GET /api/config
 * ========================================================================= */

int api_core_get_config(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    nvs_handle_t h;
    cJSON *root = cJSON_CreateObject();

    /* Power-on mode (default: restore last state). NVS_KEY_BOOT_POWER holds
     * the canonical lamp_boot_power_t value (BUG-246). */
    uint8_t boot_pwr = (uint8_t)LAMP_BOOT_POWER_RESTORE;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY_BOOT_POWER, &boot_pwr);
        nvs_close(h);
    }
    /* Report this API's own contract (0 restore / 1 off / 2 on), never the
     * raw byte (BUG-294): toggle — which only zigbee can set — and any
     * out-of-range byte report as 0, restore. */
    cJSON_AddNumberToObject(root, "power_on_mode",
                            lamp_boot_power_to_nvs_mode(
                                lamp_boot_power_from_canonical(boot_pwr)));

    /* Device name. Unset falls back to the MAC-derived factory default; a
     * stored literal "Alurix" is the pre-BUG-194-era default and is treated
     * as unset so those units pick up the distinguishable name too. */
    char name[33] = "";
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(name);
        nvs_get_str(h, NVS_KEY_DEVICE_NAME, name, &len);
        nvs_close(h);
    }
    if (name[0] == '\0' || strcmp(name, "Alurix") == 0) {
        uint8_t sta_mac[6];
        esp_read_mac(sta_mac, ESP_MAC_WIFI_STA);
        lamp_format_default_device_name(name, sizeof(name), sta_mac);
    }
    cJSON_AddStringToObject(root, "device_name", name);

    /* Enclosure profile */
    char encl[16] = "pla";
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(encl);
        nvs_get_str(h, NVS_KEY_ENCLOSURE, encl, &len);
        nvs_close(h);
    }
    cJSON_AddStringToObject(root, "enclosure", encl);

    /* Static IP settings (stored in NVS_NS_WIFI_CREDS) */
    uint8_t static_ip_en = 0;
    char static_ip[32] = "";
    char netmask[32] = "";
    char gateway[32] = "";
    char dns[32] = "";
    if (nvs_open(NVS_NS_WIFI_CREDS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY_STATIC_IP_EN, &static_ip_en);
        size_t len;
        len = sizeof(static_ip); nvs_get_str(h, NVS_KEY_STATIC_IP, static_ip, &len);
        len = sizeof(netmask);   nvs_get_str(h, NVS_KEY_NETMASK, netmask, &len);
        len = sizeof(gateway);   nvs_get_str(h, NVS_KEY_GATEWAY, gateway, &len);
        len = sizeof(dns);       nvs_get_str(h, NVS_KEY_DNS, dns, &len);
        nvs_close(h);
    }
    cJSON_AddNumberToObject(root, "static_ip_enabled", static_ip_en);
    cJSON_AddStringToObject(root, "static_ip", static_ip);
    cJSON_AddStringToObject(root, "netmask", netmask);
    cJSON_AddStringToObject(root, "gateway", gateway);
    cJSON_AddStringToObject(root, "dns", dns);

    /* Thermal management mode & custom threshold (stored in NVS_NS_THERMAL) */
    uint8_t therm_mode = 0;
    uint8_t custom_thresh = 60;
    if (nvs_open(NVS_NS_THERMAL, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY_THERM_MODE, &therm_mode);
        nvs_get_u8(h, NVS_KEY_CUSTOM_THRESH, &custom_thresh);
        nvs_close(h);
    }
    cJSON_AddNumberToObject(root, "therm_mode", therm_mode);
    cJSON_AddNumberToObject(root, "custom_thresh", custom_thresh);

    out->json = root;
    return 200;
}

/* =========================================================================
 * POST /api/config (partial update)
 * ========================================================================= */

int api_core_post_config(const char *path, const cJSON *body, api_out_t *out)
{
    nvs_handle_t h;

    /* Validate the static-IP fields before anything is written (CW-10): a
     * malformed address, or static IP enabled without a usable address, mask
     * and gateway, would strand the lamp off the network at the next boot. */
    {
        api_static_ip_t stored = { 0 };
        char s_ip[32] = "", s_nm[32] = "", s_gw[32] = "";
        if (nvs_open(NVS_NS_WIFI_CREDS, NVS_READONLY, &h) == ESP_OK) {
            nvs_get_u8(h, NVS_KEY_STATIC_IP_EN, &stored.enabled);
            size_t len;
            len = sizeof(s_ip); nvs_get_str(h, NVS_KEY_STATIC_IP, s_ip, &len);
            len = sizeof(s_nm); nvs_get_str(h, NVS_KEY_NETMASK, s_nm, &len);
            len = sizeof(s_gw); nvs_get_str(h, NVS_KEY_GATEWAY, s_gw, &len);
            nvs_close(h);
        }
        stored.ip = s_ip;
        stored.netmask = s_nm;
        stored.gateway = s_gw;
        const char *ip_err = api_check_static_ip(body, &stored);
        if (ip_err) {
            out->err = ip_err;
            return 400;
        }
    }

    esp_err_t open_err = nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h);
    if (open_err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        event_log_write("config", "Settings save failed - NVS open: %s",
                        lamp_err_str(open_err, eb, sizeof(eb)));
        out->err = "NVS open failed";
        return 500;
    }

    cJSON *it;

    it = item(body, "power_on_mode");
    if (cJSON_IsNumber(it)) {
        int v = it->valueint;
        if (v >= 0 && v <= 2) {
            /* Decode the API value, store the canonical policy (BUG-246).
             * 0/1/2 happen to coincide with lamp_boot_power_t, but the
             * decoder is what makes that a checked fact, not an accident. */
            lamp_boot_power_t policy = lamp_boot_power_from_nvs_mode((uint8_t)v);
            nvs_set_u8(h, NVS_KEY_BOOT_POWER, (uint8_t)policy);
            ESP_LOGI(TAG, "Config: power_on_mode = %d (%s)", v,
                     lamp_boot_power_name(policy));
        }
    }

    it = item(body, "device_name");
    if (cJSON_IsString(it) && strlen(it->valuestring) > 0) {
        /* Truncate to what GET /api/config can read back (CW-10): a longer
         * stored string fails nvs_get_str() and reads as the default name.
         * Cut on a character boundary so the stored name stays valid UTF-8. */
        char name_buf[API_DEVICE_NAME_MAX_BYTES + 1];
        size_t len = api_utf8_prefix_len(it->valuestring, API_DEVICE_NAME_MAX_BYTES);
        if (len > 0) {
            memcpy(name_buf, it->valuestring, len);
            name_buf[len] = '\0';
            nvs_set_str(h, NVS_KEY_DEVICE_NAME, name_buf);
            ESP_LOGI(TAG, "Config: device_name = %s", name_buf);
        }
    }

    it = item(body, "enclosure");
    if (cJSON_IsString(it)) {
        /* Only accept known values */
        if (strcmp(it->valuestring, "pla") == 0 ||
            strcmp(it->valuestring, "high-temp") == 0) {
            nvs_set_str(h, NVS_KEY_ENCLOSURE, it->valuestring);
            ESP_LOGI(TAG, "Config: enclosure = %s", it->valuestring);
        }
    }

    nvs_commit(h);
    nvs_close(h);

    /* Save Wi-Fi static IP config (NVS_NS_WIFI_CREDS) */
    if (nvs_open(NVS_NS_WIFI_CREDS, NVS_READWRITE, &h) == ESP_OK) {
        it = item(body, "static_ip_enabled");
        if (cJSON_IsNumber(it) || cJSON_IsBool(it)) {
            uint8_t en = cJSON_IsTrue(it) || (it->valueint == 1) ? 1 : 0;
            nvs_set_u8(h, NVS_KEY_STATIC_IP_EN, en);
        }
        it = item(body, "static_ip");
        if (cJSON_IsString(it)) nvs_set_str(h, NVS_KEY_STATIC_IP, it->valuestring);
        it = item(body, "netmask");
        if (cJSON_IsString(it)) nvs_set_str(h, NVS_KEY_NETMASK, it->valuestring);
        it = item(body, "gateway");
        if (cJSON_IsString(it)) nvs_set_str(h, NVS_KEY_GATEWAY, it->valuestring);
        it = item(body, "dns");
        if (cJSON_IsString(it)) nvs_set_str(h, NVS_KEY_DNS, it->valuestring);
        nvs_commit(h);
        nvs_close(h);
    }

    /* Save Thermal config (NVS_NS_THERMAL) */
    if (nvs_open(NVS_NS_THERMAL, NVS_READWRITE, &h) == ESP_OK) {
        it = item(body, "therm_mode");
        if (cJSON_IsNumber(it)) {
            uint8_t m = (uint8_t)clamp_int(it->valueint, 0, 1);
            nvs_set_u8(h, NVS_KEY_THERM_MODE, m);
        }
        it = item(body, "custom_thresh");
        if (cJSON_IsNumber(it)) {
            uint8_t ct = (uint8_t)clamp_int(it->valueint, 40, 80);
            nvs_set_u8(h, NVS_KEY_CUSTOM_THRESH, ct);
        }
        nvs_commit(h);
        nvs_close(h);
    }

    /* Apply thermal settings to active thermal manager */
    uint8_t current_therm_mode = 0;
    uint8_t current_cust_thresh = 60;
    char current_enclosure[16] = "pla";
    if (nvs_open(NVS_NS_THERMAL, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY_THERM_MODE, &current_therm_mode);
        nvs_get_u8(h, NVS_KEY_CUSTOM_THRESH, &current_cust_thresh);
        nvs_close(h);
    }
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(current_enclosure);
        nvs_get_str(h, NVS_KEY_ENCLOSURE, current_enclosure, &len);
        nvs_close(h);
    }
    if (current_therm_mode == 1) {
        thermal_manager_set_custom_threshold((float)current_cust_thresh);
    } else {
        thermal_manager_set_profile(strcmp(current_enclosure, "high-temp") == 0);
    }

    /* Return current config */
    return api_core_get_config(path, NULL, out);
}

/* =========================================================================
 * GET /api/notify — List active notification slots
 * ========================================================================= */

int api_core_get_notify(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    notify_slot_t slots[NOTIFY_MAX_SLOTS];
    int count = notification_manager_get_slots(slots);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "active", count > 0);
    cJSON_AddNumberToObject(root, "count", count);

    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < count; i++) {
        cJSON *n = cJSON_CreateObject();
        cJSON_AddNumberToObject(n, "priority", slots[i].priority);
        json_add_color(n, "color", &slots[i].color);
        cJSON_AddStringToObject(n, "effect", notification_effect_name(slots[i].effect));
        cJSON_AddNumberToObject(n, "brightness", slots[i].brightness);
        cJSON_AddNumberToObject(n, "duration", slots[i].duration_ms);
        /* Calculate remaining time */
        uint32_t elapsed = (xTaskGetTickCount() - slots[i].start_tick) * portTICK_PERIOD_MS;
        if (slots[i].duration_ms > 0 && elapsed < slots[i].duration_ms) {
            cJSON_AddNumberToObject(n, "remaining", slots[i].duration_ms - elapsed);
        } else if (slots[i].duration_ms == 0) {
            cJSON_AddStringToObject(n, "remaining", "persistent");
        } else {
            cJSON_AddNumberToObject(n, "remaining", 0);
        }
        cJSON_AddItemToArray(arr, n);
    }
    cJSON_AddItemToObject(root, "notifications", arr);

    out->json = root;
    return 200;
}

/* =========================================================================
 * POST /api/notify — Set a notification overlay
 * ========================================================================= */

int api_core_post_notify(const char *path, const cJSON *body, api_out_t *out)
{
    /* Color is required */
    rgbw_color_t color;
    if (!json_parse_color(item(body, "color"), &color)) {
        out->err = "Missing or invalid 'color' (expected [r,g,b,w])";
        return 400;
    }

    /* Effect: default to solid */
    notify_effect_t effect = NOTIFY_FX_SOLID;
    cJSON *fx_item = item(body, "effect");
    if (cJSON_IsString(fx_item)) {
        int fx = notification_effect_from_name(fx_item->valuestring);
        if (fx < 0) {
            out->err = "Invalid effect (valid: solid, pulse, flash, wipe)";
            return 400;
        }
        effect = (notify_effect_t)fx;
    }

    /* Duration: default 5000ms */
    uint32_t duration_ms = 5000;
    cJSON *dur_item = item(body, "duration");
    if (cJSON_IsNumber(dur_item)) {
        int v = dur_item->valueint;
        if (v < 0) v = 0;
        duration_ms = (uint32_t)v;
        if (duration_ms > NOTIFY_MAX_DURATION_MS) {
            duration_ms = NOTIFY_MAX_DURATION_MS;
        }
    }

    /* Priority: default 100 */
    uint8_t priority = NOTIFY_PRIORITY_DEFAULT;
    cJSON *pri_item = item(body, "priority");
    if (cJSON_IsNumber(pri_item)) {
        int v = pri_item->valueint;
        if (v < NOTIFY_PRIORITY_MIN || v > NOTIFY_PRIORITY_MAX) {
            out->err = "Priority must be 1-254";
            return 400;
        }
        priority = (uint8_t)v;
    }

    /* Brightness: default 0 (inherit) */
    uint8_t brightness = 0;
    cJSON *bri_item = item(body, "brightness");
    if (cJSON_IsNumber(bri_item)) {
        brightness = (uint8_t)clamp_int(bri_item->valueint, 0, 255);
    }

    esp_err_t err = notification_manager_set(priority, color, effect, brightness, duration_ms);
    if (err == ESP_ERR_NO_MEM) {
        out->err = "Max notifications reached (4 slots full)";
        return 400;
    } else if (err != ESP_OK) {
        char eb[LAMP_ERR_STR_LEN];
        ESP_LOGW(TAG, "notification_manager_set failed: %s",
                 lamp_err_str(err, eb, sizeof(eb)));
        out->err = "Failed to set notification";
        return 500;
    }

    ESP_LOGI(TAG, "Notification set: priority=%d effect=%s duration=%lums",
             priority, notification_effect_name(effect), (unsigned long)duration_ms);
    event_log_write("notify", "Set: pri=%d fx=%s dur=%lums",
                    priority, notification_effect_name(effect), (unsigned long)duration_ms);

    return api_core_get_notify(path, NULL, out);
}

/* =========================================================================
 * DELETE /api/notify — Clear notification(s)
 * ========================================================================= */

int api_core_delete_notify(const char *path, const cJSON *body, api_out_t *out)
{
    cJSON *all_item = item(body, "all");
    if (cJSON_IsBool(all_item) && cJSON_IsTrue(all_item)) {
        notification_manager_clear_all();
        ESP_LOGI(TAG, "All notifications cleared via API");
        event_log_write("notify", "All cleared");
        return api_core_get_notify(path, NULL, out);
    }

    cJSON *pri_item = item(body, "priority");
    if (!cJSON_IsNumber(pri_item)) {
        out->err = "Specify 'priority' (number) or 'all' (true)";
        return 400;
    }

    uint8_t priority = (uint8_t)clamp_int(pri_item->valueint, 0, 255);

    esp_err_t err = notification_manager_clear(priority);
    if (err == ESP_ERR_NOT_FOUND) {
        out->err = "No notification at that priority";
        return 400;
    }

    ESP_LOGI(TAG, "Notification cleared (priority %d) via API", priority);
    event_log_write("notify", "Cleared: pri=%d", priority);

    return api_core_get_notify(path, NULL, out);
}

/* =========================================================================
 * GET /api/pixels — Read current rendered pixel output
 * ========================================================================= */

/* {"mode":"raw"|"effect", ["effect":<name>,] "pixels":[[r,g,b,w] x 11]}.
 * GET passes the rendered frame; POST passes the raw buffer it just wrote
 * (BUG-316). Both answer the same shape. */
static cJSON *pixels_json(const rgbw_color_t *pixels, effect_id_t effect)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "mode",
                            effect == EFFECT_RAW ? "raw" : "effect");
    if (effect != EFFECT_RAW) {
        cJSON_AddStringToObject(root, "effect",
                                effects_engine_effect_name(effect));
    }

    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < LAMP_NUM_LEDS; i++) {
        cJSON *px = cJSON_CreateArray();
        cJSON_AddItemToArray(px, cJSON_CreateNumber(pixels[i].r));
        cJSON_AddItemToArray(px, cJSON_CreateNumber(pixels[i].g));
        cJSON_AddItemToArray(px, cJSON_CreateNumber(pixels[i].b));
        cJSON_AddItemToArray(px, cJSON_CreateNumber(pixels[i].w));
        cJSON_AddItemToArray(arr, px);
    }
    cJSON_AddItemToObject(root, "pixels", arr);
    return root;
}

int api_core_get_pixels(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    effects_state_t st;
    effects_engine_get_state(&st);

    rgbw_color_t pixels[LAMP_NUM_LEDS];
    effects_engine_get_rendered_pixels(pixels, LAMP_NUM_LEDS);

    out->json = pixels_json(pixels, st.effect);
    return 200;
}

/* =========================================================================
 * POST /api/pixels — Set per-pixel RGBW values (WLED-compatible format)
 *
 * Sequential format:  {"pixels": [[r,g,b,w], [r,g,b,w], ...]}
 * Sparse format:      {"pixels": [index, [r,g,b,w], index, [r,g,b,w], ...]}
 *
 * Detection: if the first element is a number → sparse; if array → sequential.
 * ========================================================================= */

int api_core_post_pixels(const char *path, const cJSON *body, api_out_t *out)
{
    cJSON *pixels_arr = item(body, "pixels");
    if (!cJSON_IsArray(pixels_arr)) {
        out->err = "Missing or invalid 'pixels' array";
        return 400;
    }

    int arr_size = cJSON_GetArraySize(pixels_arr);
    if (arr_size == 0) {
        /* Empty array = no-op, return current state */
        return api_core_get_pixels(path, NULL, out);
    }

    /* Detect mode: first element is number → sparse, array → sequential */
    cJSON *first = cJSON_GetArrayItem(pixels_arr, 0);
    bool sparse = cJSON_IsNumber(first);

    if (sparse) {
        /* Sparse mode: [index, [r,g,b,w], index, [r,g,b,w], ...] */
        /* Check every pair before writing any (CW-11): a bad pair rejects the
         * whole request rather than leaving the earlier pairs applied. */
        const char *px_err = api_check_sparse_pixels(pixels_arr, LAMP_NUM_LEDS);
        if (px_err) {
            out->err = px_err;
            return 400;
        }
        for (int i = 0; i < arr_size; i += 2) {
            int idx = cJSON_GetArrayItem(pixels_arr, i)->valueint;
            rgbw_color_t color;
            json_parse_color(cJSON_GetArrayItem(pixels_arr, i + 1), &color);
            effects_engine_set_raw_pixel((uint16_t)idx, color);
        }
    } else {
        /* Sequential mode: [[r,g,b,w], [r,g,b,w], ...] */
        if (arr_size > LAMP_NUM_LEDS) {
            out->err = "Too many pixels (max 11)";
            return 400;
        }

        /* Only the posted entries are copied into the raw buffer; LEDs
         * arr_size..10 keep what the raw buffer already held. */
        rgbw_color_t pixels[LAMP_NUM_LEDS];
        for (int i = 0; i < arr_size; i++) {
            cJSON *color_item = cJSON_GetArrayItem(pixels_arr, i);
            if (!json_parse_color(color_item, &pixels[i])) {
                out->err = "Invalid color format at index";
                return 400;
            }
        }

        effects_engine_set_raw_pixels(pixels, (uint16_t)arr_size);
    }

    ESP_LOGI(TAG, "Pixels set via API (%s, %d entries)",
             sparse ? "sparse" : "sequential", arr_size);

    /* Answer with the raw buffer just written, not the rendered frame: the
     * render task copies the raw buffer on its next tick, so the rendered
     * buffer is still the previous frame here (BUG-316). */
    rgbw_color_t raw[LAMP_NUM_LEDS];
    effects_engine_get_raw_pixels(raw, LAMP_NUM_LEDS);
    out->json = pixels_json(raw, EFFECT_RAW);
    return 200;
}

/* =========================================================================
 * DEBUG: Mock Temp (Testing Only)
 * ========================================================================= */

#if CONFIG_SMARTLAMP_TEST_API
/* GET /api/debug/output_pixels — post-blend/post-gamma frame (BUG-125).
 * The only observation point where an in-flight crossfade's intermediate
 * values are visible: /api/pixels reads the pre-blend effect buffer. */
int api_core_get_debug_output_pixels(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    rgbw_color_t pixels[LAMP_NUM_LEDS];
    esp_err_t err = effects_engine_get_output_pixels(pixels, LAMP_NUM_LEDS);
    if (err != ESP_OK) {
        out->err = "Effects engine not running";
        return 500;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < LAMP_NUM_LEDS; i++) {
        cJSON *px = cJSON_CreateArray();
        cJSON_AddItemToArray(px, cJSON_CreateNumber(pixels[i].r));
        cJSON_AddItemToArray(px, cJSON_CreateNumber(pixels[i].g));
        cJSON_AddItemToArray(px, cJSON_CreateNumber(pixels[i].b));
        cJSON_AddItemToArray(px, cJSON_CreateNumber(pixels[i].w));
        cJSON_AddItemToArray(arr, px);
    }
    cJSON_AddItemToObject(root, "pixels", arr);

    out->json = root;
    return 200;
}

/** {"success":true} — the literal these four branches have always returned. */
static int mock_temp_ok(api_out_t *out)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "success", true);
    out->json = root;
    return 200;
}

int api_core_post_mock_temp(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;

    cJSON *temp_node = item(body, "temp");
    if (temp_node && cJSON_IsNumber(temp_node)) {
        thermal_manager_set_mock_temp(temp_node->valuedouble);
        return mock_temp_ok(out);
    } else if (item(body, "clear")) {
        thermal_manager_clear_mock_temp();
        return mock_temp_ok(out);
    }

    /* BUG-123: raw ADC injection — exercises the 50-3250 mV fault window,
     * which the temperature mock bypasses. */
    cJSON *adc_node = item(body, "adc_mv");
    if (adc_node && cJSON_IsNumber(adc_node) && adc_node->valueint >= 0) {
        thermal_manager_set_mock_adc_mv(adc_node->valueint);
        return mock_temp_ok(out);
    } else if (item(body, "clear_adc")) {
        thermal_manager_clear_mock_adc();
        return mock_temp_ok(out);
    }

    out->err = "Missing 'temp' (float), 'clear' (bool), 'adc_mv' (int) or 'clear_adc' (bool)";
    return 400;
}
#endif

/* =========================================================================
 * POST /api/factory_reset, POST /api/reboot
 *
 * Both answer first and act afterwards: the transport flushes the response,
 * then calls out->after_send. Neither callback returns.
 * ========================================================================= */

static void do_factory_reset(void)
{
    lamp_factory_reset("api", "API request");
}

int api_core_post_factory_reset(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;

    cJSON *confirm = item(body, "confirm");
    if (!cJSON_IsBool(confirm) || !cJSON_IsTrue(confirm)) {
        out->err = "Safety: include {\"confirm\": true}";
        return 400;
    }

    cJSON *ok = cJSON_CreateObject();
    cJSON_AddStringToObject(ok, "status", "resetting");
    out->json = ok;
    out->after_send = do_factory_reset;
    return 200;
}

static void do_reboot(void)
{
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}

int api_core_post_reboot(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;

    event_log_write("api", "Reboot triggered via API");

    cJSON *ok = cJSON_CreateObject();
    cJSON_AddStringToObject(ok, "status", "rebooting");
    out->json = ok;
    out->after_send = do_reboot;
    return 200;
}
