// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee 3.0 Router Firmware
 *
 * Zigbee HA Color Dimmable Light using the shared effects engine.
 * Supports On/Off, Level Control, Color Control (CIE XY), Scenes,
 * Groups, and OTA Upgrade clusters.
 *
 * Features:
 *   - Zigbee 3.0 Router (mains-powered mesh repeater)
 *   - On/Off cluster → toggle LEDs
 *   - Level Control cluster → adjust brightness
 *   - Color Control cluster → CIE 1931 XY color support
 *   - Scenes cluster → mapped to shared preset_manager slots
 *   - OTA Upgrade cluster → client-side with thermal dimming
 *   - Groups cluster → HA profile compliance
 *   - Identify cluster → breathing white overlay; Trigger Effect → its effect (zb_identify.c)
 *   - Effects engine integration → full 10-effect library via shared component
 *   - Thermal management → NTC micro-throttle via shared thermal_manager
 *   - Button: single press = on/off toggle, 10-second hold = factory reset
 *   - Status LED: fast blink = joining, off = normal operation
 */

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <math.h>
#include <inttypes.h>
#include <limits.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "led_strip.h"

#include "esp_zigbee_core.h"
#include "esp_zigbee_attribute.h"
#include "ha/esp_zigbee_ha_standard.h"
#include "zboss_api.h"

#include "lamp_gpio.h"
#include "lamp_nvs.h"
#include "lamp_nvs_migrate.h"
#include "lamp_boot_validate.h"
#include "effects_engine.h"
#include "thermal_manager.h"
#include "preset_manager.h"
#include "demo_animation.h"
#include "color_math.h"
#include "esp_timer.h"
#include "event_log.h"
#include "button_handler.h"
#include "lamp_reset.h"
#include "lamp_reset_reason.h"
#include "lamp_boot_count.h"
#include "lamp_heap_monitor.h"

#include "zb_identify.h"
#include "zb_identity.h"
#include "zb_ota_accept.h"
#include "zb_zcl_values.h"
#include "zb_color_conv.h"
#include "zb_transition_parse.h"
#if CONFIG_SMARTLAMP_TEST_API
#include "zb_test_channel.h"
#endif
#include "status_led.h"
#include "lamp_err_str.h"

/* BUG-314: the OTA imageType this build advertises and accepts. Test-API
 * builds run under the bench-only type so the bench OTA packages can never
 * match a real lamp in the coordinator's compatibility check — not merely
 * never be OFFERED to one (the BUG-309 version window), but never be listed
 * for one at all, which is what ZHA's update entity displays. Shipped builds
 * cannot carry CONFIG_SMARTLAMP_TEST_API (check_shipped_config.py). */
#if CONFIG_SMARTLAMP_TEST_API
#define ZB_RUNNING_IMAGE_TYPE  ALURIX_ZB_IMAGE_TYPE_BENCH
#else
#define ZB_RUNNING_IMAGE_TYPE  ALURIX_ZB_IMAGE_TYPE
#endif

#include "version.h"

/* Firmware version — injected at build time by firmware/scripts/set_version.py */
#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "unknown"
#endif
/* Packed Zigbee OTA fileVersion (D1.4, 0x00MMmmpp) — also from set_version.py.
 * 0 compares lower than every real release, so a build without one accepts
 * any offered image rather than wedging OTA shut. */
#ifndef FIRMWARE_VERSION_PACKED
#define FIRMWARE_VERSION_PACKED 0x00000000u
#endif

static const char *TAG = "zigbee-lamp";

/* =========================================================================
 * Configuration
 * ========================================================================= */

#define ZIGBEE_ENDPOINT_ID       1
#define MANUFACTURER_NAME        "\x06" "Alurix"
#define MODEL_IDENTIFIER         ALURIX_ZB_MODEL_IDENTIFIER_ZCL  /* BUG-153 */

#define NUM_LEDS                 LAMP_NUM_LEDS
#define LED_GPIO_PIN             LAMP_GPIO_LED_DATA

/* Button timing and the gesture state machine now live in the shared
 * button_handler (BUG-166) — this firmware supplies only BUTTON_HOOKS. */

/** Global LED strip handle used by effects engine and boot demo */
static led_strip_handle_t s_led_strip = NULL;

/** Current state — updated by ZCL callbacks */
static bool     s_light_on    = false;
/* Power-on behavior decoded from NVS_KEY_BOOT_POWER at boot (BUG-245; the
 * canonical lamp_boot_power_t value since BUG-246, NVS schema v3). Applied
 * by the effects engine at init; the DEVICE_REBOOT signal handler reads it
 * to decide whether to report the resulting On/Off to the coordinator. */
static lamp_boot_power_t s_boot_power = LAMP_BOOT_POWER_RESTORE;
static uint8_t  s_light_level = 254;   /* ZCL level: 1–254 (0 = off in ZCL) */

/* Last non-zero brightness — used to restore level on bare 'On' command.
 * See ZCL §3.10.2.1.1 and ESP Zigbee SDK issue TZ-2187. */
static uint8_t  s_last_nonzero_level = 254;

/* Level change tracking to safeguard deferred level restoration */
static uint32_t s_level_change_count = 0;
static uint32_t s_restore_expected_change_count = 0;

/* Lowest lit ZCL CurrentLevel (1..254; 0 is off in ZCL).
 * ZB-10: a nightlight level (1..9) is a level the user chose and On must
 * restore it. This used to be 10, to keep the steps of a MoveToLevel(0)
 * fade-to-off (254→…→2→1→0) out of s_last_nonzero_level; that is now
 * s_fading_to_zero's job, which zb_raw_command_handler sets from every
 * Level Control command (zb_level_cmd_fades_to_zero, host-tested). */
#define MIN_RESTORE_LEVEL 1
static bool     s_fading_to_zero = false;
_Static_assert(ZB_TEMP_MEASURED_VALUE_UNKNOWN ==
               (int16_t)ESP_ZB_ZCL_TEMP_MEASUREMENT_MEASURED_VALUE_UNKNOWN,
               "zb_zcl_values.h invalid temperature must match the SDK's");
_Static_assert(ZB_LEVEL_CMD_MOVE_TO_LEVEL == ESP_ZB_ZCL_CMD_LEVEL_CONTROL_MOVE_TO_LEVEL &&
               ZB_LEVEL_CMD_MOVE_TO_LEVEL_WITH_ON_OFF ==
                   ESP_ZB_ZCL_CMD_LEVEL_CONTROL_MOVE_TO_LEVEL_WITH_ON_OFF,
               "zb_zcl_values.h command IDs must match the SDK's");
_Static_assert(ZB_CLUSTER_ON_OFF == ESP_ZB_ZCL_CLUSTER_ID_ON_OFF &&
               ZB_CLUSTER_LEVEL_CONTROL == ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL &&
               ZB_CLUSTER_COLOR_CONTROL == ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
               "zb_zcl_values.h cluster IDs must match the SDK's");

/* Animation guard — when true, ZCL state updates are deferred to prevent
 * the coordinator's device interview from corrupting the success wipe. */
static volatile bool s_animation_active = false;
static volatile bool s_has_post_wipe_state = false;
static effects_state_t s_post_wipe_state;

/* Transition time tracking for smooth state changes (ZCL transition_time, ZB-03) */
static uint32_t s_transition_time_ms = 0;
static uint32_t s_transition_set_tick = 0;
static volatile bool s_scene_sync_scheduled = false;
static uint8_t  s_pending_scene_slot = 0;
static bool s_in_deferred_sync = false;
/* ZB-12: a lighting command (zb_is_lighting_command) reached
 * zb_raw_command_handler after the last recall scheduled its sync. Only then
 * may an attribute callback inside the window cancel the sync; without it the
 * callback is the scene table's stale value or a pre-recall transition step,
 * and is dropped (zb_scene_window_attr_action). Cleared by
 * zb_schedule_scene_sync. */
static bool s_lighting_cmd_since_recall = false;
/* Which clusters those commands addressed (ZB_CMD_BIT_*): what a cancelled
 * sync must not re-sync (zb_scene_cancel_resync_cmds). Cleared with the flag. */
static uint8_t s_lighting_cmd_clusters = 0;

/* -------------------------------------------------------------------
 * Deferred brightness restoration callback (TZ-2187 workaround).
 *
 * The ESP Zigbee SDK's internal On command handler runs AFTER our
 * attribute callback returns and overwrites any CurrentLevel we set
 * synchronously.  We use esp_zb_scheduler_alarm() to schedule this
 * callback 100 ms later, inside the Zigbee task's own event loop,
 * so we always win the race.
 *
 * param — the ZCL level value to restore (fits in the 1-byte param
 *         argument of esp_zb_scheduler_alarm).
 * ------------------------------------------------------------------- */
static void deferred_brightness_restore_cb(uint8_t param)
{
    uint8_t restore_level = param;

    /* Guard: if another level command arrived while we were waiting,
     * s_level_change_count will have been incremented. Skip to avoid clobbering it. */
    if (s_level_change_count != s_restore_expected_change_count) {
        ESP_LOGD(TAG, "DeferredRestore: skipped, new level cmd arrived (%" PRIu32 " != %" PRIu32 ")",
                 s_level_change_count, s_restore_expected_change_count);
        return;
    }

    s_light_level = restore_level;

    /* Push the restored level into the ZCL attribute table so the
     * coordinator reads the correct value on its next poll/report. */
    esp_zb_zcl_set_attribute_val(
        ZIGBEE_ENDPOINT_ID,
        ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
        ESP_ZB_ZCL_ATTR_LEVEL_CONTROL_CURRENT_LEVEL_ID,
        &s_light_level, false);

    /* Apply to the effects engine */
    effects_state_t state;
    effects_engine_get_state(&state);
    state.on = true;
    state.brightness = (s_light_level >= 254) ? 255 : s_light_level + 1;
    if (!s_animation_active) {
        effects_engine_set_state(&state);
    }

    ESP_LOGD(TAG, "DeferredRestore: lvl=%d bri=%d applied",
             s_light_level, state.brightness);
    ESP_LOGI(TAG, "[TZ-2187] Deferred brightness restore applied: level=%d", s_light_level);
}

/* -------------------------------------------------------------------
 * Send an active, unsolicited ZCL attribute report to bound coordinators/clients.
 * Since this runs inside scheduler callbacks or the Zigbee event loop,
 * no esp_zb_lock is needed.
 * ------------------------------------------------------------------- */
static void report_attribute(uint16_t cluster_id, uint16_t attribute_id)
{
    /* ZB-02: Send a single unicast report to the coordinator (short address 0x0000,
     * endpoint 1). Sending both a binding-table report and a unicast fallback caused
     * every attribute report to be transmitted twice when bound to the coordinator. */
    {
        esp_zb_zcl_report_attr_cmd_t report_attr_cmd;
        memset(&report_attr_cmd, 0, sizeof(report_attr_cmd));
        
        report_attr_cmd.address_mode = ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT;
        report_attr_cmd.zcl_basic_cmd.src_endpoint = ZIGBEE_ENDPOINT_ID;
        report_attr_cmd.zcl_basic_cmd.dst_endpoint = 1;
        report_attr_cmd.zcl_basic_cmd.dst_addr_u.addr_short = 0x0000;
        
        report_attr_cmd.attributeID = attribute_id;
        report_attr_cmd.direction = ESP_ZB_ZCL_CMD_DIRECTION_TO_CLI;   /* SDK 1.6: replaces cluster_role (server attr -> client) */
        report_attr_cmd.clusterID = cluster_id;

        esp_err_t err = esp_zb_zcl_report_attr_cmd_req(&report_attr_cmd);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Unicast report failed for cluster 0x%04X attribute 0x%04X: %s",
                     cluster_id, attribute_id, esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "Sent unicast report for cluster 0x%04X attribute 0x%04X to coordinator",
                     cluster_id, attribute_id);
        }
    }
}

/* -------------------------------------------------------------------
 * Synchronize ZCL Color Control cluster attributes from an effects_state_t.
 * Used both by deferred scene recall (send_reports=true) and at boot
 * (ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT, send_reports=false — ZB-15).
 * ------------------------------------------------------------------- */
static void sync_zcl_color_from_state(const effects_state_t *state, bool send_reports)
{
    /* ZB-13: Color Cycle and Candle carry color1 = {0,0,0,0}, which matched
     * neither branch below and left the previous colour in ZCL. */
    rgbw_color_t c = zb_scene_representative_color(state->effect, state->color1);

    if (color_math_is_white_mode(&c, state->mireds)) {
        /* White / Color Temperature mode */
        esp_err_t err;
        uint16_t mired = (state->mireds >= CT_MIRED_MIN && state->mireds <= CT_MIRED_MAX)
                       ? state->mireds
                       : color_math_rgbw_to_mired(&c);
        uint8_t ct_mode = 0x02;

        s_in_deferred_sync = true;
        err = esp_zb_zcl_set_attribute_val(
            ZIGBEE_ENDPOINT_ID,
            ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
            ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_ID,
            &mired,
            false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set ZCL ColorTemp attr: %s", esp_err_to_name(err));
        } else if (send_reports) {
            report_attribute(ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_ID);
        }

        err = esp_zb_zcl_set_attribute_val(
            ZIGBEE_ENDPOINT_ID,
            ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
            ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID,
            &ct_mode,
            false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set ZCL ColorMode attr: %s", esp_err_to_name(err));
        } else if (send_reports) {
            report_attribute(ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID);
        }

        err = esp_zb_zcl_set_attribute_val(
            ZIGBEE_ENDPOINT_ID,
            ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
            ESP_ZB_ZCL_ATTR_COLOR_CONTROL_ENHANCED_COLOR_MODE_ID,
            &ct_mode,
            false);
        s_in_deferred_sync = false;
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set ZCL EnhancedColorMode attr: %s", esp_err_to_name(err));
        } else if (send_reports) {
            report_attribute(ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_ENHANCED_COLOR_MODE_ID);
        }

        ESP_LOGI(TAG, "ZCL color sync: CT mode, %d mireds", mired);
    } else if (c.r > 0 || c.g > 0 || c.b > 0) {
        /* RGB content — report as Hue/Saturation + CIE XY */
        esp_err_t err;
        /* Approximate HS from RGB for the coordinator (ZB-13) */
        uint8_t zcl_hue = 0, zcl_sat = 0;
        rgb_to_hs(c.r, c.g, c.b, &zcl_hue, &zcl_sat);
        uint8_t hs_mode = 0x00;

        /* Calculate and report sRGB CIE 1931 xy coordinates to fully sync both color spaces */
        uint16_t zcl_x = 0, zcl_y = 0;
        rgb_to_xy(c.r, c.g, c.b, &zcl_x, &zcl_y);

        s_in_deferred_sync = true;
        err = esp_zb_zcl_set_attribute_val(
            ZIGBEE_ENDPOINT_ID,
            ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
            ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID,
            &zcl_hue,
            false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set ZCL CurrentHue attr: %s", esp_err_to_name(err));
        } else if (send_reports) {
            report_attribute(ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID);
        }

        err = esp_zb_zcl_set_attribute_val(
            ZIGBEE_ENDPOINT_ID,
            ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
            ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID,
            &zcl_sat,
            false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set ZCL CurrentSaturation attr: %s", esp_err_to_name(err));
        } else if (send_reports) {
            report_attribute(ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID);
        }

        err = esp_zb_zcl_set_attribute_val(
            ZIGBEE_ENDPOINT_ID,
            ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
            ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID,
            &zcl_x,
            false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set ZCL CurrentX attr: %s", esp_err_to_name(err));
        } else if (send_reports) {
            report_attribute(ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID);
        }

        err = esp_zb_zcl_set_attribute_val(
            ZIGBEE_ENDPOINT_ID,
            ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
            ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID,
            &zcl_y,
            false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set ZCL CurrentY attr: %s", esp_err_to_name(err));
        } else if (send_reports) {
            report_attribute(ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID);
        }

        err = esp_zb_zcl_set_attribute_val(
            ZIGBEE_ENDPOINT_ID,
            ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
            ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID,
            &hs_mode,
            false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set ZCL ColorMode attr (HS): %s", esp_err_to_name(err));
        } else if (send_reports) {
            report_attribute(ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID);
        }

        err = esp_zb_zcl_set_attribute_val(
            ZIGBEE_ENDPOINT_ID,
            ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
            ESP_ZB_ZCL_ATTR_COLOR_CONTROL_ENHANCED_COLOR_MODE_ID,
            &hs_mode,
            false);
        s_in_deferred_sync = false;
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to set ZCL EnhancedColorMode attr (HS): %s", esp_err_to_name(err));
        } else if (send_reports) {
            report_attribute(ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_ENHANCED_COLOR_MODE_ID);
        }

        ESP_LOGI(TAG, "ZCL color sync: HS mode, Hue=%d Sat=%d, XY=(%d,%d)", zcl_hue, zcl_sat, zcl_x, zcl_y);
    }
}

/* -------------------------------------------------------------------
 * Deferred Scene Attribute Synchronization Callback - Staggered Phases
 *
 * Phase 1: On/Off and Level synchronized first.
 * Phase 2: Color Control attributes (Color Mode, Enhanced Color Mode,
 *          Color Temp or Current Hue/Sat) synchronized 150 ms later.
 * ------------------------------------------------------------------- */

static void deferred_scene_sync_color_cb(uint8_t param)
{
    uint8_t slot = param;
    if (!s_scene_sync_scheduled || slot != s_pending_scene_slot) {
        return;
    }
    ESP_LOGI(TAG, "Executing deferred Scene %d / Preset %d color attribute synchronization (Phase 2)", slot, slot);

    /* Use the preset's configured color1 to determine the ZCL color mode.
     *
     * We deliberately do NOT use effects_engine_get_state() here because for
     * animation effects (e.g. EFFECT_ALERT pulsing), the live engine state
     * reflects the instantaneous pixel color, which can be all-zero at a
     * "fade-to-dark" phase of the animation cycle. If all channels are zero,
     * neither the CT branch nor the HS branch fires and the stale ColorMode
     * attribute from the previous ZCL command is left unchanged.
     *
     * preset_manager_load() returns the configured base color1 (e.g. {255,0,0,0}
     * for Alert), which is always valid for mode selection. Fall back to the
     * live engine state only if the preset cannot be loaded. */
    effects_state_t target_state = {0};
    preset_t preset;
    if (preset_manager_load(slot, &preset) == ESP_OK) {
        target_state = preset.state;
        ESP_LOGI(TAG, "Scene %d color mode sync: using preset color1=(%d,%d,%d,%d)",
                 slot, target_state.color1.r, target_state.color1.g,
                 target_state.color1.b, target_state.color1.w);
    } else {
        /* Fallback: read live state (e.g. static effects where preset load fails) */
        effects_engine_get_state(&target_state);
        ESP_LOGW(TAG, "Scene %d color mode sync: preset load failed, using live state color1=(%d,%d,%d,%d)",
                 slot, target_state.color1.r, target_state.color1.g,
                 target_state.color1.b, target_state.color1.w);
    }

    sync_zcl_color_from_state(&target_state, true);

    s_scene_sync_scheduled = false;
    s_pending_scene_slot = 0;
}

/* -------------------------------------------------------------------
 * Write and report the ZCL On/Off and CurrentLevel attributes from an
 * effects_state_t, and make it the ZCL view of the lamp (s_light_on,
 * s_light_level). Used by scene Phase 1 and by a cancelled scene sync
 * (ZB-12). is_report = false writes locally first; the reports follow.
 * ------------------------------------------------------------------- */
static void sync_zcl_onoff_level_from_state(const effects_state_t *state)
{
    esp_err_t err;

    s_light_on    = state->on;
    s_light_level = zb_level_from_brightness(state->brightness);

    s_in_deferred_sync = true;
    err = esp_zb_zcl_set_attribute_val(
        ZIGBEE_ENDPOINT_ID,
        ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
        ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID,
        &s_light_on,
        false);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set ZCL OnOff attr value: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "Set ZCL OnOff attr value to %d successfully", s_light_on);
        report_attribute(ESP_ZB_ZCL_CLUSTER_ID_ON_OFF, ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID);
    }

    err = esp_zb_zcl_set_attribute_val(
        ZIGBEE_ENDPOINT_ID,
        ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
        ESP_ZB_ZCL_ATTR_LEVEL_CONTROL_CURRENT_LEVEL_ID,
        &s_light_level,
        false);
    s_in_deferred_sync = false;
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set ZCL Level attr value: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "Set ZCL Level attr value to %d successfully", s_light_level);
        report_attribute(ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL, ESP_ZB_ZCL_ATTR_LEVEL_CONTROL_CURRENT_LEVEL_ID);
    }
}

static void deferred_scene_sync_cb(uint8_t param)
{
    uint8_t slot = param;
    if (!s_scene_sync_scheduled || slot != s_pending_scene_slot) {
        return;
    }
    ESP_LOGI(TAG, "Executing deferred Scene %d / Preset %d attribute synchronization (Phase 1)", slot, slot);

    effects_state_t state;
    preset_t preset;
    if (preset_manager_load(slot, &preset) == ESP_OK) {
        ESP_LOGI(TAG, "Scene %d sync (Phase 1): on=%d bri=%d (from preset, bypasses ZBOSS race)",
                 slot, preset.state.on, preset.state.brightness);
        state = preset.state;
        /* Re-apply preset to effects engine to restore state after any ZBOSS SDK callback clobbering */
        effects_engine_set_state(&preset.state);
    } else {
        /* Fallback: read live state (should not happen in normal operation) */
        ESP_LOGW(TAG, "Scene %d sync: preset load failed — falling back to effects engine", slot);
        effects_engine_get_state(&state);
        ESP_LOGI(TAG, "Sync retrieved effects engine state: on=%d, brightness=%d, color1=(%d,%d,%d,%d)",
                 state.on, state.brightness,
                 state.color1.r, state.color1.g, state.color1.b, state.color1.w);
    }

    sync_zcl_onoff_level_from_state(&state);

    /* Schedule Phase 2 (Color Control) 150 ms later to avoid congestion */
    esp_zb_scheduler_alarm(deferred_scene_sync_color_cb, slot, 150);
}

/** Cancel any pending Scene Recall attribute sync alarms (ZB-12). */
static void zb_cancel_pending_scene_sync(void)
{
    if (s_scene_sync_scheduled && s_pending_scene_slot != 0) {
        esp_zb_scheduler_alarm_cancel(deferred_scene_sync_cb, s_pending_scene_slot);
        esp_zb_scheduler_alarm_cancel(deferred_scene_sync_color_cb, s_pending_scene_slot);
    }
    s_scene_sync_scheduled = false;
    s_pending_scene_slot = 0;
}

/**
 * A command cancelled scene @p slot's sync inside its window (ZB-12): still
 * tell the coordinator the parts of the scene that command does not set
 * (@p resync, zb_scene_cancel_resync), or HA keeps their pre-scene values.
 * The scene's state is the preset's, as in Phase 2: an animated effect's
 * live colour can be all-zero mid-cycle.
 */
static void zb_scene_sync_remainder(uint8_t slot, uint8_t resync)
{
    if (resync == 0) {
        return;
    }
    effects_state_t scene = {0};
    preset_t preset;
    if (preset_manager_load(slot, &preset) == ESP_OK) {
        scene = preset.state;
    } else {
        effects_engine_get_state(&scene);
    }
    if (resync & ZB_SCENE_RESYNC_ONOFF_LEVEL) {
        sync_zcl_onoff_level_from_state(&scene);
    }
    if (resync & ZB_SCENE_RESYNC_COLOR) {
        sync_zcl_color_from_state(&scene, true);
    }
}

/** Schedule (or replace) a deferred Scene Recall sync for @p slot (ZB-12). */
static void zb_schedule_scene_sync(uint8_t slot, uint32_t delay_ms)
{
    zb_cancel_pending_scene_sync();
    s_pending_scene_slot = slot;
    s_scene_sync_scheduled = true;
    s_lighting_cmd_since_recall = false;
    s_lighting_cmd_clusters = 0;
    esp_zb_scheduler_alarm(deferred_scene_sync_cb, slot, delay_ms);
}



/* Color conversion functions are now in the shared color_math library.
 * See firmware/shared/include/color_math.h for API and output contract. */

static void led_strip_init(void)
{
    led_strip_config_t strip_config = {
        .strip_gpio_num   = LED_GPIO_PIN,
        .max_leds         = NUM_LEDS,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRBW,
        .led_model        = LED_MODEL_SK6812,
        .flags = {
            .invert_out = false,
        },
    };

    led_strip_spi_config_t spi_config = {
        .spi_bus = SPI2_HOST,
        .flags = {
            .with_dma = true,
        },
    };

    ESP_ERROR_CHECK(led_strip_new_spi_device(&strip_config, &spi_config, &s_led_strip));
    led_strip_clear(s_led_strip);
    ESP_LOGI(TAG, "LED strip created — %d × SK6812 RGBW on GPIO %d", NUM_LEDS, LED_GPIO_PIN);
}

/**
 * Apply current on/off + level state to the effects engine, on top of
 * @p state (colour, effect).
 */
static void light_apply_state_over(effects_state_t *state)
{
    state->on = s_light_on;
    if (s_light_level > 0) {
        state->brightness = (s_light_level >= 254) ? 255 : s_light_level + 1;
    } else {
        state->brightness = 0;
    }
    effects_engine_set_state(state);
}

/**
 * Apply current on/off + level state to the effects engine.
 */
static void light_apply_state(void)
{
    effects_state_t state;
    effects_engine_get_state(&state);
    light_apply_state_over(&state);
}

/* =========================================================================
 * Status LED (ZB-08, ZB-18)
 *
 * Delegates to the shared timer-based status_led driver (firmware/shared/src/
 * status_led.c) instead of dedicating a 4 KB FreeRTOS task stack.
 * Joining/steering uses STATUS_LED_SLOW_BLINK (1 Hz: 500 ms on / 500 ms off)
 * per REQ §8, and starts OFF on boot so an already-commissioned lamp does not
 * flash blue before DEVICE_REBOOT completes.
 * ========================================================================= */

static volatile bool s_status_led_active = false;

static void zb_status_led_sync(void)
{
    status_led_pattern_t want = s_status_led_active ? STATUS_LED_SLOW_BLINK
                                                    : STATUS_LED_OFF;
    /* Setting a pattern restarts its cycle, so a burst of signals while
     * steering would hold the LED in its "on" half. */
    if (status_led_get_pattern() != want) {
        status_led_set_pattern(want);
    }
}

/* Delay from a Scene Recall to its deferred attribute sync (Phase 1). */
#define ZB_SCENE_SYNC_DELAY_MS  500

/* =========================================================================
 * Identify overlay (BUG-444, REQ §5.3)
 *
 * zb_identify.c decides what shows; this is the clock, the lock and the hook.
 * The engine's overlay hook replaces the rendered frame and leaves s_state
 * alone, so nothing here can reach NVS: a power cut mid-Identify boots the
 * lamp's own state, and that state is what shows when the overlay ends.
 *
 * Started and ended on the Zigbee task, canceled from the button task too,
 * read by the render task: hence the spinlock.
 * ========================================================================= */

/* Identify Time is unknown only if the attribute read fails; the stack's
 * identify-off notification still ends the overlay earlier than this. */
#define IDENTIFY_FALLBACK_MS 10000u

static zb_identify_t s_identify;
static portMUX_TYPE  s_identify_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool s_identify_clear_pending = false;

static uint32_t identify_now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void identify_start(uint32_t duration_ms)
{
    /* A button cancel still waiting to clear Identify Time must not zero the
     * time of this newer Identify. */
    s_identify_clear_pending = false;

    portENTER_CRITICAL(&s_identify_mux);
    bool changed = zb_identify_start(&s_identify, ZB_IDENTIFY_TIMED,
                                     identify_now_ms(), duration_ms);
    portEXIT_CRITICAL(&s_identify_mux);
    if (changed) {
        ESP_LOGI(TAG, "Identify start: %s for %" PRIu32 " ms",
                 zb_identify_kind_name(ZB_IDENTIFY_TIMED), duration_ms);
    }
}

/* A user command, scene recall or the stack's own stop. Safe on any task;
 * returns true if an overlay was showing. */
static bool identify_cancel(const char *why)
{
    portENTER_CRITICAL(&s_identify_mux);
    bool was_running = zb_identify_stop(&s_identify);
    portEXIT_CRITICAL(&s_identify_mux);
    if (was_running) {
        ESP_LOGI(TAG, "Identify end: %s", why);
    }
    return was_running;
}

static void identify_timed_off(const char *why)
{
    portENTER_CRITICAL(&s_identify_mux);
    bool ended = zb_identify_timed_off(&s_identify);
    portEXIT_CRITICAL(&s_identify_mux);
    if (ended) {
        ESP_LOGI(TAG, "Identify end: %s", why);
    }
}

/* Zigbee task only: stop the stack's countdown, so Identify Query answers the
 * truth after a command has canceled the overlay. */
static void identify_clear_time_attr(void)
{
    uint16_t zero = 0;
    s_identify_clear_pending = false;
    esp_zb_zcl_set_attribute_val(ZIGBEE_ENDPOINT_ID,
                                 ESP_ZB_ZCL_CLUSTER_ID_IDENTIFY,
                                 ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
                                 ESP_ZB_ZCL_ATTR_IDENTIFY_IDENTIFY_TIME_ID,
                                 &zero, false);
}

/* The stack's notification covers what the raw handler does not see as an
 * Identify command: a Write Attributes to Identify Time, and the countdown
 * reaching zero. */
static void identify_notify_cb(uint8_t identify_on)
{
    /* The stack's countdown belongs to the timed Identify, never to a Trigger
     * Effect that happens to be showing. */
    if (!identify_on) {
        identify_timed_off("identify time over");
        return;
    }
    portENTER_CRITICAL(&s_identify_mux);
    bool may_show = zb_identify_timed_may_show(&s_identify);
    portEXIT_CRITICAL(&s_identify_mux);
    if (!may_show) {
        return;
    }
    uint32_t duration_ms = IDENTIFY_FALLBACK_MS;
    esp_zb_zcl_attr_t *attr = esp_zb_zcl_get_attribute(
        ZIGBEE_ENDPOINT_ID, ESP_ZB_ZCL_CLUSTER_ID_IDENTIFY,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ESP_ZB_ZCL_ATTR_IDENTIFY_IDENTIFY_TIME_ID);
    if (attr && attr->data_p && *(uint16_t *)attr->data_p > 0) {
        duration_ms = (uint32_t)(*(uint16_t *)attr->data_p) * 1000u;
    }
    identify_start(duration_ms);
}

/* Strong definition of the engine's weak overlay hook. Runs on the render
 * task every frame, so the lock covers only a copy of the state. */
bool notification_manager_render(rgbw_color_t *pixels, uint16_t num_leds, uint32_t frame);
bool notification_manager_render(rgbw_color_t *pixels, uint16_t num_leds, uint32_t frame)
{
    (void)frame;
    uint32_t now = identify_now_ms();

    portENTER_CRITICAL(&s_identify_mux);
    bool ended = zb_identify_expire(&s_identify, now);
    zb_identify_t snapshot = s_identify;
    portEXIT_CRITICAL(&s_identify_mux);

    if (ended) {
        ESP_LOGI(TAG, "Identify end: expired");
    }
    return zb_identify_render(&snapshot, now, pixels, num_leds);
}

/**
 * Recall Scene @p scene_id (1-6 → preset slot 1-6) and schedule its deferred
 * ZCL sync (ZB-12). The one implementation behind both recall paths (ZB-05):
 * the raw ZCL intercept, which takes every recall addressed to our endpoint,
 * and the SDK's RECALL_SCENE callback.
 *
 * @return ESP_OK, ESP_ERR_NOT_FOUND for a scene outside 1-6, or the preset
 *         manager's error when the preset could not be activated.
 */
static esp_err_t zb_recall_scene(uint8_t scene_id)
{
    if (scene_id < 1 || scene_id > 6) {
        ESP_LOGW(TAG, "Scene %d is not supported. Only Scenes 1-6 are preloaded.", scene_id);
        return ESP_ERR_NOT_FOUND;
    }
    if (identify_cancel("scene recall")) {
        identify_clear_time_attr();
    }
    esp_err_t act = preset_manager_activate(scene_id);
    if (act != ESP_OK) {
        /* BUG-236: a failed activate drops the whole recall — no deferred
         * sync runs, so the coordinator silently keeps its previous colour
         * mode and the lamp never changes (run 32943399127: a zero-length
         * preset_06.json made activate return ESP_ERR_INVALID_SIZE). That
         * read as an intermittent colour-mode bug for months. Record it
         * persistently so the next occurrence is one DUMP_LOG away. */
        ESP_LOGW(TAG, "Scene %d could not be loaded: %s", scene_id, esp_err_to_name(act));
        event_log_write("zigbee", "Scene %d recall DROPPED: preset %d %s",
                        scene_id, scene_id, esp_err_to_name(act));
        return act;
    }
    ESP_LOGI(TAG, "Scene %d mapped to Preset %d and activated.", scene_id, scene_id);
    if (s_animation_active) {
        /* ZB-09: the preset went to the engine, not to the wipe's cache, so
         * a command cached before this recall would put the old effect back
         * when the wipe ends. Drop it; the hand-off reads the engine, and a
         * later command is cached on top of the scene. */
        s_has_post_wipe_state = false;
    }
    /* Cancels any prior pending scene sync (ZB-12). */
    zb_schedule_scene_sync(scene_id, ZB_SCENE_SYNC_DELAY_MS);
    return ESP_OK;
}

/* =========================================================================
 * Button Handler (BUG-166)
 *
 * The gesture state machine lives in firmware/shared/src/button_handler.c and
 * is host-tested there (test_button_logic.c). This file used to carry a second
 * hand-written copy of it — same debounce, same 10 s hold, polled at 20 ms
 * instead of 10 — with no test at any layer. Only the two things a press MEANS
 * to a Zigbee lamp are left here.
 *
 * Zigbee locking (ZB-06): the SDK requires esp_zb_lock_acquire() around every
 * Zigbee API call made outside its own callbacks. Everything else in this file
 * runs inside them (ZCL/raw/signal handlers, scheduler alarms); the two button
 * hooks below run on the shared handler's "button" task and take the lock, as
 * does the end of success_wipe_task (ZB-09). The lock is a mutex the stack
 * creates inside esp_zb_init(), and the button task starts before
 * zigbee_task, so the hooks also wait for s_zb_stack_ready.
 * ========================================================================= */

/** Set by zigbee_task just before it enters the stack's main loop. */
static volatile bool s_zb_stack_ready = false;

/** Longest the button task waits for the Zigbee lock. */
#define ZB_LOCK_TIMEOUT_MS  500

/** A button toggle changed the light but could not hand its report to the
 *  Zigbee task (stack not up yet, lock busy). temp_report_cb, already on that
 *  task every 10 s, sends it; a ZCL On/Off command clears it. */
static volatile bool s_onoff_report_pending = false;

/**
 * A physical press toggled the lamp. Tell the coordinator.
 *
 * Without this the lamp changes state and ZHA never finds out, so the HA
 * entity sits at the stale value until the next poll or command — the gap
 * ZB-59 covers.
 */
/**
 * Runs on the Zigbee task: write the ZCL OnOff attribute and REPORT it.
 *
 * The report is the part that was missing. Setting the attribute with
 * check_change=false only updates the local database — the coordinator is
 * never told, so ZHA's entity stayed at its last known value until something
 * else happened to refresh it. The old button_task had the same gap, which is
 * why a physical press has never reached Home Assistant; ZB-59 caught it the
 * first time it ran.
 *
 * Marshalled onto the Zigbee scheduler rather than done in the button task:
 * ZBOSS is not thread-safe, and report_attribute() documents that it must run
 * inside a scheduler callback or the Zigbee event loop.
 */
static void button_report_onoff_cb(uint8_t param)
{
    (void)param;

    esp_zb_zcl_set_attribute_val(
        ZIGBEE_ENDPOINT_ID,
        ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
        ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID,
        &s_light_on,
        false);

    report_attribute(ESP_ZB_ZCL_CLUSTER_ID_ON_OFF, ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID);

    /* A press canceled Identify; the button task may not touch the stack. */
    if (s_identify_clear_pending) {
        identify_clear_time_attr();
    }
}

static void button_on_toggle(bool on)
{
    s_light_on = on;

    /* BUG-444: the press wins over Identify. */
    if (identify_cancel("button")) {
        s_identify_clear_pending = true;
    }

    /* Re-apply through the ZCL view of brightness: the shared handler has
     * already flipped the engine's on/off, but s_light_level is the level the
     * coordinator believes in and light_apply_state() is what reconciles them. */
    light_apply_state();

    /* Hand the ZCL write + report to the Zigbee task (see the callback). The
     * scheduler call is itself a Zigbee SDK API and this is the button task,
     * so it needs the stack lock (ZB-06). Bounded: a press must never wedge
     * the task that also watches for the 10 s factory-reset hold. A report
     * that cannot be handed over now is left pending for temp_report_cb —
     * dropped, HA would show the wrong state until ZHA's next poll, which can
     * be an hour away. */
    if (!s_zb_stack_ready) {
        ESP_LOGW(TAG, "Button toggle: Zigbee stack not running yet, report deferred");
        s_onoff_report_pending = true;
        return;
    }
    if (!esp_zb_lock_acquire(pdMS_TO_TICKS(ZB_LOCK_TIMEOUT_MS))) {
        ESP_LOGW(TAG, "Button toggle: Zigbee lock busy for %d ms, report deferred",
                 ZB_LOCK_TIMEOUT_MS);
        s_onoff_report_pending = true;
        return;
    }
    s_onoff_report_pending = false;     /* this report carries the same state */
    esp_zb_scheduler_alarm(button_report_onoff_cb, 0, 50);
    esp_zb_lock_release();
}

#if CONFIG_SMARTLAMP_TEST_API
/* =========================================================================
 * TEST:ZB_ATTRS (BUG-439, ZB-65) — the light endpoint's attribute table as
 * the stack holds it after registration: for each cluster, every attribute's
 * id, ZCL type, access bits and manufacturer code. ZB-65 compares this with
 * a golden table captured on SDK 1.5.1, so an SDK bump that changes the wire
 * model (an attribute's type or access) fails a test instead of surprising a
 * coordinator. Test-API only: production builds cannot contain it.
 *
 * Read under the stack lock (ZB-06) into a local copy, printed after release,
 * so a slow USB console never holds the Zigbee task up.
 * ========================================================================= */
typedef struct {
    uint16_t cluster_id;
    uint8_t  role;
} zb_test_cluster_ref_t;

/* The clusters the endpoint carries today (esp_zb_color_dimmable_light_ep_create
 * plus what zigbee_create_endpoint() adds), always printed, absent ones as
 * absent. zb_test_attrs_dump() also scans every other cluster id, so one that
 * appears outside this list is printed as present and diffs too. */
static const zb_test_cluster_ref_t ZB_TEST_ATTR_CLUSTERS[] = {
    { ESP_ZB_ZCL_CLUSTER_ID_BASIC,             ESP_ZB_ZCL_CLUSTER_SERVER_ROLE },
    { ESP_ZB_ZCL_CLUSTER_ID_IDENTIFY,          ESP_ZB_ZCL_CLUSTER_SERVER_ROLE },
    { ESP_ZB_ZCL_CLUSTER_ID_IDENTIFY,          ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE },
    { ESP_ZB_ZCL_CLUSTER_ID_GROUPS,            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE },
    { ESP_ZB_ZCL_CLUSTER_ID_SCENES,            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE },
    { ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,            ESP_ZB_ZCL_CLUSTER_SERVER_ROLE },
    { ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL,     ESP_ZB_ZCL_CLUSTER_SERVER_ROLE },
    { ESP_ZB_ZCL_CLUSTER_ID_OTA_UPGRADE,       ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE },
    { ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,     ESP_ZB_ZCL_CLUSTER_SERVER_ROLE },
    { ESP_ZB_ZCL_CLUSTER_ID_TEMP_MEASUREMENT,  ESP_ZB_ZCL_CLUSTER_SERVER_ROLE },
};
#define ZB_TEST_ATTR_CLUSTER_COUNT \
    (sizeof(ZB_TEST_ATTR_CLUSTERS) / sizeof(ZB_TEST_ATTR_CLUSTERS[0]))
#define ZB_TEST_ATTR_MAX  96u

typedef struct {
    uint16_t cluster_id;
    uint8_t  role;
    uint16_t attr_id;
    uint8_t  type;
    uint8_t  access;
    uint16_t manuf_code;
} zb_test_attr_row_t;

/* Collects one cluster's attribute rows. Called under the stack lock. */
static bool zb_test_attrs_collect(const esp_zb_zcl_cluster_t *cl, uint16_t cluster_id,
                                  uint8_t role, zb_test_attr_row_t *rows, size_t *n)
{
    for (uint16_t a = 0; a < cl->attr_count && cl->attr_desc_list != NULL; a++) {
        const esp_zb_zcl_attr_t *attr = &cl->attr_desc_list[a];
        if (attr->id == 0xFFFFu) {      /* ZBOSS list terminator */
            break;
        }
        if (*n >= ZB_TEST_ATTR_MAX) {
            return false;
        }
        rows[(*n)++] = (zb_test_attr_row_t){
            .cluster_id = cluster_id,
            .role = role,
            .attr_id = attr->id,
            .type = attr->type,
            .access = attr->access,
            .manuf_code = attr->manuf_code,
        };
    }
    return true;
}

static bool zb_test_attrs_is_known(uint16_t cluster_id, uint8_t role)
{
    for (size_t c = 0; c < ZB_TEST_ATTR_CLUSTER_COUNT; c++) {
        if (ZB_TEST_ATTR_CLUSTERS[c].cluster_id == cluster_id &&
            ZB_TEST_ATTR_CLUSTERS[c].role == role) {
            return true;
        }
    }
    return false;
}

#define ZB_TEST_ATTR_EXTRA_MAX  16u

static void zb_test_attrs_dump(void)
{
    if (!s_zb_stack_ready) {
        printf("TEST_ERR zigbee stack not running\n");
        fflush(stdout);
        return;
    }
    static zb_test_attr_row_t rows[ZB_TEST_ATTR_MAX];
    static zb_test_cluster_ref_t extra[ZB_TEST_ATTR_EXTRA_MAX];
    bool present[ZB_TEST_ATTR_CLUSTER_COUNT] = { false };
    size_t n = 0;
    size_t n_extra = 0;
    bool truncated = false;

    if (!esp_zb_lock_acquire(pdMS_TO_TICKS(ZB_LOCK_TIMEOUT_MS))) {
        printf("TEST_ERR zigbee lock busy\n");
        fflush(stdout);
        return;
    }
    /* The known slots first: they keep the golden's shape, absent ones included. */
    for (size_t c = 0; c < ZB_TEST_ATTR_CLUSTER_COUNT; c++) {
        const zb_test_cluster_ref_t *ref = &ZB_TEST_ATTR_CLUSTERS[c];
        esp_zb_zcl_cluster_t *cl = esp_zb_zcl_get_cluster(
            ZIGBEE_ENDPOINT_ID, ref->cluster_id, ref->role);
        if (cl == NULL) {
            continue;
        }
        present[c] = true;
        truncated |= !zb_test_attrs_collect(cl, ref->cluster_id, ref->role, rows, &n);
    }
    esp_zb_lock_release();

    /* Then every other standard (0x0000-0x0FFF) and manufacturer-specific
     * (0xFC00-0xFFFE) cluster id in both roles, so a cluster a future SDK's
     * esp_zb_color_dimmable_light_ep_create() adds is a diff too (BUG-438).
     * The lock is taken per block of ids so the Zigbee task is never held
     * up for the whole scan. */
    static const struct { uint32_t lo, hi; } ranges[] = {
        { 0x0000u, 0x0FFFu }, { 0xFC00u, 0xFFFEu },
    };
    for (size_t r = 0; r < sizeof(ranges) / sizeof(ranges[0]); r++) {
        for (uint32_t base = ranges[r].lo; base <= ranges[r].hi; base += 256u) {
            uint32_t top = base + 255u;
            if (top > ranges[r].hi) {
                top = ranges[r].hi;
            }
            if (!esp_zb_lock_acquire(pdMS_TO_TICKS(ZB_LOCK_TIMEOUT_MS))) {
                printf("TEST_ERR zigbee lock busy\n");
                fflush(stdout);
                return;
            }
            for (uint32_t id = base; id <= top; id++) {
                for (uint8_t role = ESP_ZB_ZCL_CLUSTER_SERVER_ROLE;
                     role <= ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE; role++) {
                    if (zb_test_attrs_is_known((uint16_t)id, role)) {
                        continue;
                    }
                    esp_zb_zcl_cluster_t *cl = esp_zb_zcl_get_cluster(
                        ZIGBEE_ENDPOINT_ID, (uint16_t)id, role);
                    if (cl == NULL) {
                        continue;
                    }
                    if (n_extra >= ZB_TEST_ATTR_EXTRA_MAX) {
                        truncated = true;
                        continue;
                    }
                    extra[n_extra++] = (zb_test_cluster_ref_t){ (uint16_t)id, role };
                    truncated |= !zb_test_attrs_collect(cl, (uint16_t)id, role, rows, &n);
                }
            }
            esp_zb_lock_release();
        }
    }

    printf("TEST_ZB_ATTRS_BEGIN ep=%u\n", (unsigned)ZIGBEE_ENDPOINT_ID);
    for (size_t c = 0; c < ZB_TEST_ATTR_CLUSTER_COUNT; c++) {
        const zb_test_cluster_ref_t *ref = &ZB_TEST_ATTR_CLUSTERS[c];
        printf("ZB_CLUSTER cl=0x%04x role=%u %s\n", (unsigned)ref->cluster_id,
               (unsigned)ref->role, present[c] ? "present" : "absent");
    }
    for (size_t e = 0; e < n_extra; e++) {
        printf("ZB_CLUSTER cl=0x%04x role=%u present\n",
               (unsigned)extra[e].cluster_id, (unsigned)extra[e].role);
    }
    for (size_t i = 0; i < n; i++) {
        printf("ZB_ATTR cl=0x%04x role=%u id=0x%04x type=0x%02x access=0x%02x mfg=0x%04x\n",
               (unsigned)rows[i].cluster_id, (unsigned)rows[i].role,
               (unsigned)rows[i].attr_id, (unsigned)rows[i].type,
               (unsigned)rows[i].access, (unsigned)rows[i].manuf_code);
    }
    /* clusters= lets the reader reject a reply that lost a ZB_CLUSTER line. */
    printf("TEST_ZB_ATTRS_END count=%u clusters=%u%s\n", (unsigned)n,
           (unsigned)(ZB_TEST_ATTR_CLUSTER_COUNT + n_extra),
           truncated ? " truncated" : "");
    fflush(stdout);
}

/* The event log takes one test-command sink; this one serves both Zigbee
 * TEST: commands. Anything it does not recognise falls through to the
 * shared handlers (return false). */
static bool zb_test_cmd_sink(const char *line)
{
    if (zb_test_channel_serial_sink(line)) {
        return true;
    }
    if (line != NULL && strncmp(line, "TEST:ZB_ATTRS", 13) == 0 &&
        (line[13] == '\0' || isspace((unsigned char)line[13]))) {
        zb_test_attrs_dump();
        return true;
    }
    /* BUG-444: the last frame sent to the strip, so a test can see Identify. */
    if (line != NULL && strcmp(line, "TEST:GET_PIXELS") == 0) {
        rgbw_color_t px[LAMP_NUM_LEDS];
        if (effects_engine_get_output_pixels(px, LAMP_NUM_LEDS) != ESP_OK) {
            printf("TEST_ERR pixels unavailable\n");
            return true;
        }
        printf("TEST_PIXELS");
        for (int i = 0; i < LAMP_NUM_LEDS; i++) {
            printf(" %u,%u,%u,%u", px[i].r, px[i].g, px[i].b, px[i].w);
        }
        printf("\n");
        return true;
    }
    return false;
}
#endif /* CONFIG_SMARTLAMP_TEST_API */

/**
 * The 10 s hold has erased NVS/LittleFS/otadata; clear the Zigbee stack's own
 * store too, which lives outside all of them.
 *
 * esp_zb_factory_reset() erases zb_storage and restarts — the shared handler
 * calls this AFTER the erase for exactly that reason, and restarts itself if
 * this returns. It is a Zigbee SDK API called from the button task, so it runs
 * under the stack lock (ZB-06). The hold is also how a user recovers a lamp
 * whose stack has hung, so the lock wait is bounded: if the stack is not
 * running, or will not give up its lock, zb_storage is erased directly. A
 * write the stack makes after that is moot — the restart follows within 1 s.
 */
static void button_on_factory_reset(void)
{
    if (s_zb_stack_ready &&
        esp_zb_lock_acquire(pdMS_TO_TICKS(ZB_LOCK_TIMEOUT_MS))) {
        ESP_LOGW(TAG, "Factory reset: erasing Zigbee NVRAM...");
        esp_zb_factory_reset();     /* restarts; reaching the line below means it did not */
        esp_zb_lock_release();
    }

    ESP_LOGW(TAG, "Factory reset: erasing zb_storage directly");
    const esp_partition_t *zb = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "zb_storage");
    if (zb) {
        esp_err_t err = esp_partition_erase_range(zb, 0, zb->size);
        if (err != ESP_OK) {
            char es[LAMP_ERR_STR_LEN];
            ESP_LOGE(TAG, "zb_storage erase failed: %s",
                     lamp_err_str(err, es, sizeof(es)));
        }
    }
}

static const button_handler_hooks_t BUTTON_HOOKS = {
    .on_toggle        = button_on_toggle,
    .on_factory_reset = button_on_factory_reset,
};

/* =========================================================================
 * OTA Upgrade Client (BUG-154, ota-architecture.md §3.4)
 *
 * Standard Zigbee OTA Upgrade cluster (0x0019) client. The coordinator
 * (ZHA / Zigbee2MQTT) serves an .ota package built by
 * firmware/scripts/build_zigbee_ota.py; ZBOSS parses the ZCL OTA file
 * header and streams the payload here. We write the Upgrade Image
 * sub-element into the INACTIVE app slot via esp_ota, flip the boot
 * partition only after esp_ota_end() validates the image, and reboot into
 * BUG-140's 30 s validation window (Tier 1 rolls back a bad image).
 *
 * LED policy during transfer (REQ §10.4, BUG-18's shared pattern): the
 * render-path transfer cap is set to 20% at transfer start and restored
 * to 1.0 on EVERY end path — success, failure, or abort. User-visible
 * brightness is never touched (this replaced an ad-hoc 40/255 clamp of
 * the user brightness).
 * ========================================================================= */

/* Zigbee OTA sub-element header: u16 tag + u32 length, little-endian. */
#define OTA_ELEMENT_HEADER_LEN        6
#define OTA_ELEMENT_TAG_UPGRADE_IMAGE 0x0000
#define OTA_TRANSFER_LED_CAP          0.20f   /* REQ §10.4: ≤20% while flashing */

static const esp_partition_t *s_ota_partition = NULL;
static esp_ota_handle_t s_ota_handle = 0;
static bool     s_ota_in_progress = false;    /* between STATUS_START and terminal */
static bool     s_ota_flash_open = false;     /* esp_ota_begin succeeded, not ended */
static bool     s_ota_element_header_done = false;
static uint32_t s_ota_element_size = 0;       /* Upgrade Image element payload bytes */
static uint32_t s_ota_element_written = 0;
static uint8_t  s_ota_header_buf[OTA_ELEMENT_HEADER_LEN];
static uint8_t  s_ota_header_have = 0;
static uint32_t s_ota_last_log_bucket = 0;

/* BUG-291: the identity vetted at QueryNextImageResponse, carried forward to
 * STATUS_START. The SDK does NOT populate msg->ota_header at START — it
 * arrives all-zero — so START cannot re-derive identity from the message and
 * must not try: doing so rejected every legitimate image as
 * "wrong-manufacturer" and made Zigbee OTA impossible to complete. What START
 * can still enforce is that a transfer only begins for an offer we actually
 * approved, which is what this pair records. */
static bool s_ota_offer_vetted = false;
static zb_ota_image_identity_t s_ota_vetted_identity = {0};

/** Reset all OTA transfer state and restore the LED transfer cap.
 *  Every terminal path — success handoff aside (we reboot), failure,
 *  abort — funnels through here so the restore can never be missed. */
static void zb_ota_reset_state(void)
{
    if (s_ota_flash_open) {
        esp_ota_abort(s_ota_handle);
        s_ota_flash_open = false;
    }
    s_ota_handle = 0;
    s_ota_partition = NULL;
    s_ota_in_progress = false;
    s_ota_element_header_done = false;
    s_ota_element_size = 0;
    s_ota_element_written = 0;
    s_ota_header_have = 0;
    s_ota_last_log_bucket = 0;
    /* One vetted offer authorises one transfer (BUG-291) — a later START must
     * be preceded by its own approved QueryNextImageResponse. */
    s_ota_offer_vetted = false;
    effects_engine_set_transfer_cap(1.0f);
}

/** QueryNextImageResponse: approve or reject the offered image before any
 *  block is transferred. Returning non-ESP_OK rejects the download. */
static esp_err_t zb_ota_query_image_resp_handler(
    const esp_zb_zcl_ota_upgrade_query_image_resp_message_t *msg)
{
    if (msg->info.status != ESP_ZB_ZCL_STATUS_SUCCESS) {
        return ESP_OK;
    }
    /* NO_IMAGE_AVAILABLE (and any other non-success query status) is the
     * routine answer to the periodic query timer and every manual check —
     * the response carries no identity fields worth vetting. Bail before
     * evaluation, or each empty poll would write a spurious
     * "wrong-manufacturer" rejection into the persistent event log
     * (noise + flash wear). */
    if (msg->query_status != ESP_ZB_ZCL_STATUS_SUCCESS) {
        ESP_LOGD(TAG, "OTA query: no image available (status 0x%02x)",
                 msg->query_status);
        return ESP_OK;
    }
    zb_ota_image_identity_t offered = {
        .manufacturer_code = msg->manufacturer_code,
        .image_type        = msg->image_type,
        .file_version      = msg->file_version,
    };
    zb_ota_verdict_t verdict = zb_ota_evaluate_image(&offered, ZB_RUNNING_IMAGE_TYPE,
                                                     FIRMWARE_VERSION_PACKED);
    if (verdict != ZB_OTA_ACCEPT) {
        ESP_LOGW(TAG, "OTA offer rejected (%s): mfr=0x%04x type=0x%04x "
                 "ver=0x%08" PRIx32 " (running 0x%08" PRIx32 ")",
                 zb_ota_verdict_name(verdict), offered.manufacturer_code,
                 offered.image_type, offered.file_version,
                 (uint32_t)FIRMWARE_VERSION_PACKED);
        /* BUG-348: the persistent line carries the offer and the running
         * version, or a "downgrade-refused" report cannot say what was
         * offered against what. */
        event_log_write("ota", "Zigbee OTA offer rejected: %s mfr=0x%04x "
                        "type=0x%04x ver=0x%08" PRIx32 " running=0x%08" PRIx32,
                        zb_ota_verdict_name(verdict), offered.manufacturer_code,
                        offered.image_type, offered.file_version,
                        (uint32_t)FIRMWARE_VERSION_PACKED);
        return ESP_FAIL;
    }
    /* Carry the vetted identity to STATUS_START (BUG-291). */
    s_ota_vetted_identity = offered;
    s_ota_offer_vetted = true;
    ESP_LOGI(TAG, "OTA offer accepted: ver=0x%08" PRIx32 " size=%" PRIu32 " bytes",
             offered.file_version, msg->image_size);
    event_log_write("ota", "Zigbee OTA offer accepted: 0x%08" PRIx32,
                    offered.file_version);
    return ESP_OK;
}

/** Consume payload bytes into the sub-element parser; write Upgrade Image
 *  bytes to flash. Returns ESP_OK or the failing esp_ota error. */
static esp_err_t zb_ota_receive_block(const uint8_t *data, uint16_t len)
{
    esp_err_t ret = ESP_OK;

    /* The 6-byte sub-element header precedes the image and may in theory
     * straddle block boundaries — accumulate it byte-wise. */
    while (!s_ota_element_header_done && len > 0) {
        s_ota_header_buf[s_ota_header_have++] = *data++;
        len--;
        if (s_ota_header_have == OTA_ELEMENT_HEADER_LEN) {
            uint16_t tag = (uint16_t)s_ota_header_buf[0]
                         | ((uint16_t)s_ota_header_buf[1] << 8);
            s_ota_element_size = (uint32_t)s_ota_header_buf[2]
                               | ((uint32_t)s_ota_header_buf[3] << 8)
                               | ((uint32_t)s_ota_header_buf[4] << 16)
                               | ((uint32_t)s_ota_header_buf[5] << 24);
            if (tag != OTA_ELEMENT_TAG_UPGRADE_IMAGE) {
                ESP_LOGE(TAG, "OTA element tag 0x%04x unsupported", tag);
                event_log_write("ota", "Zigbee OTA element tag 0x%04x unsupported", tag);
                return ESP_ERR_INVALID_ARG;
            }
            if (s_ota_element_size == 0 ||
                s_ota_element_size > s_ota_partition->size) {
                ESP_LOGE(TAG, "OTA element size %" PRIu32 " invalid for slot %s "
                         "(%" PRIu32 " bytes)", s_ota_element_size,
                         s_ota_partition->label, (uint32_t)s_ota_partition->size);
                /* BUG-348: one of the two ESP_ERR_INVALID_SIZE causes — named
                 * here, because the caller's line cannot tell them apart. */
                event_log_write("ota", "Zigbee OTA element size %" PRIu32
                                " invalid for slot (%" PRIu32 " bytes)",
                                s_ota_element_size, (uint32_t)s_ota_partition->size);
                return ESP_ERR_INVALID_SIZE;
            }
            s_ota_element_header_done = true;
            ESP_LOGI(TAG, "OTA Upgrade Image element: %" PRIu32 " bytes -> %s",
                     s_ota_element_size, s_ota_partition->label);
        }
    }

    if (len > 0 && s_ota_element_header_done) {
        /* Stream-integrity guard: the element header declared exactly how
         * many image bytes follow. A block that would take us past that is
         * a corrupt or misframed stream — fail NOW (into the caller's
         * cleanup funnel) rather than riding the whole transfer to an
         * esp_ota_end failure. (The SDK message carries no offset, so a
         * consumed-bytes bound is the strongest cheap check available;
         * short delivery is caught symmetrically at STATUS_CHECK.) */
        uint32_t remaining = s_ota_element_size - s_ota_element_written;
        if (len > remaining) {
            ESP_LOGE(TAG, "OTA stream overran the Upgrade Image element: "
                     "%u bytes arriving at offset %" PRIu32 " exceed the "
                     "declared %" PRIu32 " — corrupt/misframed stream",
                     (unsigned)len, s_ota_element_written, s_ota_element_size);
            /* BUG-348: the other ESP_ERR_INVALID_SIZE cause. */
            event_log_write("ota", "Zigbee OTA stream overrun: %u bytes at %"
                            PRIu32 " of %" PRIu32, (unsigned)len,
                            s_ota_element_written, s_ota_element_size);
            return ESP_ERR_INVALID_SIZE;
        }
        ret = esp_ota_write(s_ota_handle, data, len);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed at %" PRIu32 ": %s",
                     s_ota_element_written, esp_err_to_name(ret));
            return ret;
        }
        s_ota_element_written += len;
        uint32_t bucket = s_ota_element_written >> 16;  /* log every 64 KB */
        if (bucket != s_ota_last_log_bucket) {
            s_ota_last_log_bucket = bucket;
            ESP_LOGI(TAG, "OTA progress: %" PRIu32 "/%" PRIu32 " bytes",
                     s_ota_element_written, s_ota_element_size);
        }
    }
    return ret;
}

/** OTA upgrade state machine (ESP_ZB_CORE_OTA_UPGRADE_VALUE_CB_ID). */
static esp_err_t zb_ota_upgrade_status_handler(
    const esp_zb_zcl_ota_upgrade_value_message_t *msg)
{
    esp_err_t ret = ESP_OK;

    if (msg->info.status != ESP_ZB_ZCL_STATUS_SUCCESS) {
        return ESP_OK;
    }

    switch (msg->upgrade_status) {
    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_START: {
        /* A new START supersedes any stale transfer (e.g. server restart).
         * Reset FIRST — even a rejected offer must not leave the previous
         * esp_ota handle open (it would block the next esp_ota_begin) or
         * the LEDs stuck at the transfer cap. */
        if (s_ota_in_progress) {
            ESP_LOGW(TAG, "OTA start while transfer active — dropping stale transfer");
            zb_ota_reset_state();
        }
        /* BUG-291: do NOT re-derive identity from msg->ota_header here — the
         * SDK leaves it all-zero at START, so evaluating it rejected every
         * legitimate image as "wrong-manufacturer" and no Zigbee OTA could
         * ever complete. Identity was vetted at QueryNextImageResponse; what
         * START enforces is that this transfer belongs to an offer we
         * approved. The image's real header bytes are validated where they
         * actually arrive — in the RECEIVE block stream, against the
         * element's declared length (s_ota_element_* / STATUS_CHECK) — and
         * esp_ota_end() authenticates the image contents at FINISH. */
        if (!s_ota_offer_vetted) {
            ESP_LOGW(TAG, "OTA start with no vetted offer — refusing "
                          "(running 0x%08" PRIx32 ")",
                     (uint32_t)FIRMWARE_VERSION_PACKED);
            event_log_write("ota", "Zigbee OTA start refused: no vetted offer");
            return ESP_FAIL;
        }
        const zb_ota_image_identity_t offered = s_ota_vetted_identity;
        s_ota_partition = esp_ota_get_next_update_partition(NULL);
        if (s_ota_partition == NULL) {
            /* BUG-349: this exit used to skip the reset, leaving the offer
             * vetted after the transfer had already been abandoned. */
            ESP_LOGE(TAG, "No inactive OTA slot available");
            event_log_write("ota", "Zigbee OTA start failed: no inactive slot "
                            "(offer 0x%08" PRIx32 ")", offered.file_version);
            zb_ota_reset_state();
            return ESP_FAIL;
        }
        ret = esp_ota_begin(s_ota_partition, OTA_WITH_SEQUENTIAL_WRITES, &s_ota_handle);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_begin(%s) failed: %s",
                     s_ota_partition->label, esp_err_to_name(ret));
            event_log_write("ota", "Zigbee OTA begin failed: %s", esp_err_to_name(ret));
            zb_ota_reset_state();
            return ret;
        }
        s_ota_flash_open = true;
        s_ota_in_progress = true;
        /* BUG-18 pattern: cap render output, leave user brightness alone.
         * Restored by zb_ota_reset_state() on every terminal path. */
        effects_engine_set_transfer_cap(OTA_TRANSFER_LED_CAP);
        ESP_LOGI(TAG, "OTA transfer start: 0x%08" PRIx32 " -> 0x%08" PRIx32 " into %s",
                 (uint32_t)FIRMWARE_VERSION_PACKED, offered.file_version,
                 s_ota_partition->label);
        event_log_write("ota", "Zigbee OTA start: 0x%08" PRIx32 " -> 0x%08" PRIx32,
                        (uint32_t)FIRMWARE_VERSION_PACKED, offered.file_version);
        break;
    }

    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_RECEIVE:
        if (!s_ota_in_progress) {
            return ESP_FAIL;
        }
        if (msg->payload_size > 0 && msg->payload != NULL) {
            ret = zb_ota_receive_block(msg->payload, msg->payload_size);
            if (ret != ESP_OK) {
                char es[LAMP_ERR_STR_LEN];
                event_log_write("ota", "Zigbee OTA transfer failed: %s at %"
                                PRIu32 "/%" PRIu32,
                                lamp_err_str(ret, es, sizeof(es)),
                                s_ota_element_written, s_ota_element_size);
                zb_ota_reset_state();
                return ret;
            }
        }
        break;

    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_APPLY:
        ESP_LOGI(TAG, "OTA apply — final checks before upgrade end");
        break;

    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_CHECK:
        /* Download finished — the Upgrade Image element must be complete.
         * (Checked against the element's own declared length; esp_ota_end
         * validates the image contents at FINISH.) */
        ret = (s_ota_in_progress && s_ota_element_header_done &&
               s_ota_element_written == s_ota_element_size) ? ESP_OK : ESP_FAIL;
        ESP_LOGI(TAG, "OTA download check: %s (%" PRIu32 "/%" PRIu32 " bytes)",
                 ret == ESP_OK ? "complete" : "INCOMPLETE",
                 s_ota_element_written, s_ota_element_size);
        if (ret != ESP_OK) {
            event_log_write("ota", "Zigbee OTA incomplete: %" PRIu32 "/%" PRIu32,
                            s_ota_element_written, s_ota_element_size);
            zb_ota_reset_state();
        }
        break;

    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_FINISH: {
        if (!s_ota_in_progress || !s_ota_flash_open) {
            return ESP_FAIL;
        }
        const esp_partition_t *target = s_ota_partition;
        ret = esp_ota_end(s_ota_handle);
        s_ota_flash_open = false;
        if (ret != ESP_OK) {
            /* Invalid image: bad magic, wrong chip, truncated — slot unchanged. */
            ESP_LOGE(TAG, "esp_ota_end failed — image rejected: %s",
                     esp_err_to_name(ret));
            event_log_write("ota", "Zigbee OTA image invalid: %s",
                            esp_err_to_name(ret));
            zb_ota_reset_state();
            return ret;
        }
        ret = esp_ota_set_boot_partition(target);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_set_boot_partition(%s) failed: %s",
                     target->label, esp_err_to_name(ret));
            event_log_write("ota", "Zigbee OTA set-boot failed: %s",
                            esp_err_to_name(ret));
            zb_ota_reset_state();
            return ret;
        }
        event_log_write("ota", "Zigbee OTA complete: rebooting into %s "
                        "(validation window arms on boot)", target->label);
        ESP_LOGI(TAG, "OTA complete — rebooting into %s", target->label);
        esp_restart();
        break;  /* not reached */
    }

    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_BUSY:
        /* BUSY announces a rejected SECOND offer ("another download in
         * progress, deny new image") — the current transfer is still
         * streaming and must not be reset (zb_ota_accept.h). */
        if (!zb_ota_busy_is_terminal(s_ota_in_progress)) {
            ESP_LOGI(TAG, "OTA busy: second offer denied — active transfer continues");
            return ESP_OK;
        }
        zb_ota_reset_state();
        break;

    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_ABORT:
    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_ERROR:
    case ESP_ZB_ZCL_OTA_UPGRADE_STATUS_SERVER_NOT_FOUND:
        if (s_ota_in_progress) {
            ESP_LOGW(TAG, "OTA transfer ended without upgrade (status 0x%04x)",
                     msg->upgrade_status);
            /* BUG-348: progress, so a transfer that died at 3% and one that
             * died at 97% do not leave the same line. */
            event_log_write("ota", "Zigbee OTA aborted (status 0x%04x) at %"
                            PRIu32 "/%" PRIu32, msg->upgrade_status,
                            s_ota_element_written, s_ota_element_size);
        }
        zb_ota_reset_state();
        break;

    default:
        break;
    }
    return ret;
}

/* =========================================================================
 * Zigbee Stack
 * ========================================================================= */

/**
 * ZCL attribute change callback.
 * Handles On/Off and Level Control attribute writes from the coordinator.
 */
static esp_err_t zb_action_handler(esp_zb_core_action_callback_id_t callback_id, const void *message)
{
    if (callback_id == ESP_ZB_CORE_SET_ATTR_VALUE_CB_ID) {
        const esp_zb_zcl_set_attr_value_message_t *msg =
            (const esp_zb_zcl_set_attr_value_message_t *)message;

        if (msg->info.status != ESP_ZB_ZCL_STATUS_SUCCESS) {
            return ESP_OK;
        }

        if (msg->info.dst_endpoint != ZIGBEE_ENDPOINT_ID) {
            return ESP_OK;
        }

        bool update_onoff = false;
        bool update_level = false;
        bool update_color = false;
        bool was_off = false;

        if (s_in_deferred_sync) {
            return ESP_OK;
        }

        /* On/Off cluster */
        if (msg->info.cluster == ESP_ZB_ZCL_CLUSTER_ID_ON_OFF) {
            if (msg->attribute.id == ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID &&
                msg->attribute.data.type == ESP_ZB_ZCL_ATTR_TYPE_BOOL) {
                bool new_on = *(bool *)msg->attribute.data.value;
                was_off = (!s_light_on && new_on);
                s_light_on = new_on;
                ESP_LOGI(TAG, "ZCL On/Off → %s (was_off=%d)", s_light_on ? "ON" : "OFF", was_off);
                ESP_LOGD(TAG, "zcl-dbg: OnOff=%s lvl=%d saved=%d was_off=%d",
                         s_light_on ? "ON" : "OFF", s_light_level, s_last_nonzero_level, was_off);
                update_onoff = true;
            } else if (msg->attribute.id == ESP_ZB_ZCL_ATTR_ON_OFF_START_UP_ON_OFF &&
                       msg->attribute.data.type == ESP_ZB_ZCL_ATTR_TYPE_8BIT_ENUM) {
                uint8_t val = *(uint8_t *)msg->attribute.data.value;
                ESP_LOGI(TAG, "ZCL StartUpOnOff written → 0x%02X", val);
                /* BUG-246: persist the canonical policy, not the ZCL byte —
                 * custom-wifi reads the same key after a protocol switch. */
                lamp_boot_power_t policy = lamp_boot_power_from_zcl_startup(val);
                nvs_handle_t dev_cfg;
                if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &dev_cfg) == ESP_OK) {
                    nvs_set_u8(dev_cfg, NVS_KEY_BOOT_POWER, (uint8_t)policy);
                    nvs_commit(dev_cfg);
                    nvs_close(dev_cfg);
                    ESP_LOGI(TAG, "StartUpOnOff persisted to NVS: 0x%02X (%s)",
                             val, lamp_boot_power_name(policy));
                }
            }
        }

        /* Level Control cluster */
        if (msg->info.cluster == ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL) {
            if (msg->attribute.id == ESP_ZB_ZCL_ATTR_LEVEL_CONTROL_CURRENT_LEVEL_ID &&
                msg->attribute.data.type == ESP_ZB_ZCL_ATTR_TYPE_U8) {
                s_light_level = *(uint8_t *)msg->attribute.data.value;
                s_level_change_count++;
                ESP_LOGI(TAG, "ZCL Level → %d", s_light_level);
                ESP_LOGD(TAG, "zcl-dbg: Level=%d on=%s saved=%d",
                         s_light_level, s_light_on ? "ON" : "OFF", s_last_nonzero_level);

                /* Track last meaningful level for On-command restoration (§3.10.2.1.1).
                 * Any lit level counts, 1..9 included, except the steps the SDK
                 * reports while a MoveToLevel(0) fades to off (ZB-10). */
                if (zb_level_is_restorable(s_light_level, s_fading_to_zero)) {
                    s_last_nonzero_level = s_light_level;
                    ESP_LOGD(TAG, "zcl-dbg: Saved restore lvl=%d", s_light_level);
                }

                /* Fix TZ-2187 side-effect: MoveToLevelWithOnOff(0) zeroes
                 * CurrentLevel but the SDK fails to set OnOff=false, leaving
                 * the device in an inconsistent on=1/level=0 state.  We
                 * explicitly sync OnOff to false whenever level hits 0. */
                if (s_light_level == 0) {
                    s_fading_to_zero = false;
                    s_light_on = false;
                    static bool onoff_false = false;
                    esp_zb_zcl_set_attribute_val(
                        ZIGBEE_ENDPOINT_ID,
                        ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,
                        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
                        ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID,
                        &onoff_false, false);
                    /* Bug fix: also flag update_onoff so the effects engine
                     * state block below will set state.on = false.  Without
                     * this, the NVS saves on=true/bri=0 — an inconsistent
                     * state that causes brightness=0 after reboot. */
                    update_onoff = true;
                    ESP_LOGD(TAG, "zcl-dbg: Level=0: forced OnOff=false (+update)");
                } else {
                    /* ZCL §3.10.2.1.1: writing a non-zero Level attribute while OFF
                     * does NOT automatically turn the light ON (unless it's an OnOff-linked
                     * command, which separately writes to the OnOff cluster). Maintaining this
                     * ensures writing level-while-off works properly without raw turn_on. */
                    if (s_light_on) {
                        s_light_on = true;
                    }
                }
                update_level = true;
            }
        }

        /* Color Control cluster — trigger on any color-related attribute change */
        if (msg->info.cluster == ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL) {
            if (msg->attribute.id == ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID ||
                msg->attribute.id == ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID ||
                msg->attribute.id == ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID ||
                msg->attribute.id == ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID ||
                msg->attribute.id == ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_ID) {
                update_color = true;
            }
        }

        if (update_onoff || update_level || update_color) {
            /* ZB-12 / #72 (ZB-30, ZB-31, ZB-34): while a scene sync is pending,
             * ZBOSS fires these callbacks with the scene table's stale values,
             * and a transition started before the recall keeps stepping. Both
             * are dropped; Phase 1 re-applies the preset. A lighting command
             * received after the recall cancels the sync instead, so it is not
             * overwritten 100-650 ms later — and the scene's attributes it does
             * not set are still reported (zb_scene_sync_remainder). */
            switch (zb_scene_window_attr_action(s_scene_sync_scheduled,
                                                s_lighting_cmd_since_recall)) {
            case ZB_SCENE_ATTR_DROP:
                ESP_LOGI(TAG, "Ignoring ZCL attr write during pending scene sync (slot recall in progress)");
                return ESP_OK;
            case ZB_SCENE_ATTR_CANCEL_SYNC: {
                uint8_t slot = s_pending_scene_slot;
                ESP_LOGI(TAG, "Cancelling pending scene %d sync due to new ZCL command", slot);
                zb_cancel_pending_scene_sync();
                /* From the commands, not this callback: it may be a stale
                 * step of a pre-recall transition (#390 review). */
                zb_scene_sync_remainder(slot, zb_scene_cancel_resync_cmds(
                    s_lighting_cmd_clusters));
                break;
            }
            case ZB_SCENE_ATTR_APPLY:
            default:
                break;
            }

            effects_state_t state;
            if (s_animation_active && s_has_post_wipe_state) {
                /* ZB-09: build on what is already waiting, or a later On/Off
                 * or Level callback would drop an earlier colour command. */
                state = s_post_wipe_state;
            } else {
                effects_engine_get_state(&state);
            }

            if (update_onoff) {
                state.on = s_light_on;
                if (s_light_on && !update_level && (was_off || s_light_level == 0)) {
                    /* ZCL §3.10.2.1.1: On command should restore previous level.
                     * The ESP Zigbee SDK doesn't handle this correctly (TZ-2187):
                     * after our callback returns the SDK overwrites CurrentLevel
                     * back to the SDK's internal value. We use esp_zb_scheduler_alarm()
                     * to defer our restoration by 100 ms, safely inside the Zigbee event loop
                     * AFTER the SDK has finished its own On command processing. */
                    uint8_t restore_from = (s_last_nonzero_level >= MIN_RESTORE_LEVEL)
                                         ? s_last_nonzero_level : 254;

                    /* Apply to hardware immediately so there's no visible delay */
                    state.brightness = (restore_from >= 254) ? 255 : restore_from + 1;

                    ESP_LOGD(TAG, "zcl-dbg: RESTORE queued: saved=%d, bri=%d (deferred 100ms)",
                             restore_from, state.brightness);
                    ESP_LOGI(TAG, "[TZ-2187] Scheduling deferred brightness restore: level=%d", restore_from);

                    /* Schedule the ZCL attribute write for after the SDK settles */
                    s_restore_expected_change_count = s_level_change_count;
                    esp_zb_scheduler_alarm(
                        deferred_brightness_restore_cb,
                        restore_from,
                        100);

                } else {
                    ESP_LOGD(TAG, "zcl-dbg: OnOff applied: on=%s lvl=%d ul=%d (no restore)",
                             s_light_on ? "ON" : "OFF", s_light_level, update_level);
                }
            }

            if (update_level) {
                state.brightness = (s_light_level >= 254) ? 255 : s_light_level + 1;
                ESP_LOGD(TAG, "zcl-dbg: Level applied: bri=%d", state.brightness);
            }

            if (update_color) {
                /* Per Rule 4: Zigbee color commands snap the lamp back to Solid effect */
                state.effect = EFFECT_SOLID;

                /* Determine which color mode the coordinator is using */
                uint8_t color_mode = 0x02; /* default: Color Temperature (0x02), not XY (0x01) */
                esp_zb_zcl_attr_t *mode_attr = esp_zb_zcl_get_attribute(
                    ZIGBEE_ENDPOINT_ID, ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL,
                    ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID);
                if (mode_attr && mode_attr->data_p) {
                    color_mode = *(uint8_t *)mode_attr->data_p;
                }

                if (color_mode == 0x00) {
                    /* --- Hue/Saturation mode --- */
                    uint8_t hue = 0, sat = 0;
                    esp_zb_zcl_attr_t *h = esp_zb_zcl_get_attribute(ZIGBEE_ENDPOINT_ID, ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID);
                    esp_zb_zcl_attr_t *s = esp_zb_zcl_get_attribute(ZIGBEE_ENDPOINT_ID, ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID);
                    if (h && h->data_p) hue = *(uint8_t *)h->data_p;
                    if (s && s->data_p) sat = *(uint8_t *)s->data_p;
                    state.color1 = color_math_hsv_to_rgbw(hue, sat);
                    state.mireds = 0;
                    ESP_LOGI(TAG, "ZCL Color (HS): Hue=%d Sat=%d → RGBW(%d,%d,%d,%d)",
                             hue, sat, state.color1.r, state.color1.g, state.color1.b, state.color1.w);

                } else if (color_mode == 0x02) {
                    /* --- Color Temperature mode --- */
                    uint16_t mired = ESP_ZB_ZCL_COLOR_CONTROL_COLOR_TEMPERATURE_DEF_VALUE;
                    esp_zb_zcl_attr_t *ct = esp_zb_zcl_get_attribute(ZIGBEE_ENDPOINT_ID, ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_ID);
                    if (ct && ct->data_p) mired = *(uint16_t *)ct->data_p;
                    state.color1 = color_math_mired_to_rgbw(mired);
                    state.mireds = mired;
                    ESP_LOGI(TAG, "ZCL Color (CT): %d mireds → RGBW(%d,%d,%d,%d)",
                             mired, state.color1.r, state.color1.g, state.color1.b, state.color1.w);

                } else {
                    /* --- CIE XY mode (0x01, default) --- */
                    uint16_t x = 0x616b, y = 0x607d; /* warm white default */
                    esp_zb_zcl_attr_t *attr_x = esp_zb_zcl_get_attribute(ZIGBEE_ENDPOINT_ID, ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_X_ID);
                    esp_zb_zcl_attr_t *attr_y = esp_zb_zcl_get_attribute(ZIGBEE_ENDPOINT_ID, ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_Y_ID);
                    if (attr_x && attr_x->data_p) x = *(uint16_t *)attr_x->data_p;
                    if (attr_y && attr_y->data_p) y = *(uint16_t *)attr_y->data_p;
                    float fx = (float)x / 65536.0f;
                    float fy = (float)y / 65536.0f;
                    state.color1 = color_math_cie_to_rgbw(fx, fy, 1.0f);
                    state.mireds = 0;
                    ESP_LOGI(TAG, "ZCL Color (XY): X=%.4f Y=%.4f → RGBW(%d,%d,%d,%d)",
                             fx, fy, state.color1.r, state.color1.g, state.color1.b, state.color1.w);
                }
            }

            ESP_LOGI(TAG, "ZCL FX Update: On=%d Lvl=%d Eff=%d", state.on, state.brightness, state.effect);
            if (!s_animation_active) {
                uint32_t now = xTaskGetTickCount();
                uint16_t active_transition_ms = 0;
                if (s_transition_time_ms > 0 && (now - s_transition_set_tick) <= pdMS_TO_TICKS(150)) {
                    active_transition_ms = (s_transition_time_ms > FX_TRANSITION_MAX_MS)
                                         ? FX_TRANSITION_MAX_MS
                                         : (uint16_t)s_transition_time_ms;
                }

                if (active_transition_ms > 0) {
                    effects_engine_set_state_with_transition(&state, active_transition_ms);
                } else {
                    effects_engine_set_state(&state);
                }
            } else {
                /* ZB-09: Cache full effects_state_t (including color/effect/mireds)
                 * so success_wipe_task applies it when the celebration wipe finishes. */
                s_post_wipe_state = state;
                s_has_post_wipe_state = true;
                ESP_LOGI(TAG, "Animation active — ZCL state cached, will apply after wipe");
            }
        }

    } else if (callback_id == ESP_ZB_CORE_SCENES_RECALL_SCENE_CB_ID) {
        const esp_zb_zcl_recall_scene_message_t *msg = (const esp_zb_zcl_recall_scene_message_t *)message;
        ESP_LOGI(TAG, "Recall Scene requested: Group=0x%04x Scene=%d", msg->group_id, msg->scene_id);
        
        /* Normally unreachable: zb_raw_command_handler answers every recall
         * addressed to our endpoint. Same helper either way (ZB-05). */
        esp_err_t act = zb_recall_scene(msg->scene_id);
        if (act != ESP_OK && act != ESP_ERR_NOT_FOUND) {
            return ESP_FAIL;
        }

    } else if (callback_id == ESP_ZB_CORE_SCENES_STORE_SCENE_CB_ID) {
        const esp_zb_zcl_store_scene_message_t *msg = (const esp_zb_zcl_store_scene_message_t *)message;
        ESP_LOGI(TAG, "Store Scene requested: Group=0x%04x Scene=%d", msg->group_id, msg->scene_id);
        ESP_LOGW(TAG, "Store Scene rejected: Scenes are read-only and mapped to factory presets 1-6.");
        /* We do not save anything to preset_manager. The factory presets remain intact. */
        return ESP_FAIL;

    } else if (callback_id == ESP_ZB_CORE_OTA_UPGRADE_VALUE_CB_ID) {
        /* BUG-154: full OTA client state machine (thermal dim now via the
         * shared transfer cap inside the handler — BUG-18 pattern). */
        return zb_ota_upgrade_status_handler(
            (const esp_zb_zcl_ota_upgrade_value_message_t *)message);

    } else if (callback_id == ESP_ZB_CORE_OTA_UPGRADE_QUERY_IMAGE_RESP_CB_ID) {
        return zb_ota_query_image_resp_handler(
            (const esp_zb_zcl_ota_upgrade_query_image_resp_message_t *)message);
    }

    return ESP_OK;
}

/**
 * Low-level raw ZCL command intercept handler.
 * Used to bypass ZBOSS's internal Scenes table check and handle Scene Recall 1-6.
 */
static bool zb_raw_command_handler(uint8_t bufid)
{
    zb_zcl_parsed_hdr_t *cmd_info = ZB_BUF_GET_PARAM(bufid, zb_zcl_parsed_hdr_t);
    if (!cmd_info) {
        return false;
    }

    ESP_LOGI(TAG, "zb_raw_command_handler: cluster_id=0x%04X, cmd_id=0x%02X, dst_endpoint=%d, common=%d",
             cmd_info->cluster_id, cmd_info->cmd_id,
             cmd_info->addr_data.common_data.dst_endpoint,
             cmd_info->is_common_command);

    /* REQ §13.3: the persistent log records lighting commands — one line per
     * command, never per attribute step: a transition reports every
     * intermediate level, which is what flooded the log as "zcl-dbg" (ZB-01). */
    if (!cmd_info->is_common_command &&
        cmd_info->addr_data.common_data.dst_endpoint == ZIGBEE_ENDPOINT_ID &&
        (cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_ON_OFF ||
         cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL ||
         cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL ||
         cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_SCENES)) {
        event_log_write("zcl", "Cmd cluster=0x%04x cmd=0x%02x",
                        cmd_info->cluster_id, cmd_info->cmd_id);
    }

    /* ZB-12: this, not an attribute callback, is what tells a command from
     * the SDK's own scene and transition writes (zb_scene_window_attr_action). */
    if (zb_is_lighting_command(cmd_info->cluster_id, cmd_info->is_common_command,
                               cmd_info->addr_data.common_data.dst_endpoint ==
                                   ZIGBEE_ENDPOINT_ID)) {
        s_lighting_cmd_since_recall = true;
        s_lighting_cmd_clusters |= zb_lighting_cmd_bit(cmd_info->cluster_id);
        /* The coordinator set On/Off itself; a button report still waiting
         * for the Zigbee task is stale now. */
        if (cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_ON_OFF) {
            s_onoff_report_pending = false;
        }
        /* BUG-444: a received command wins over Identify. */
        if (identify_cancel("lighting command")) {
            identify_clear_time_attr();
        }
    }

    /* BUG-444: Identify and Trigger Effect. Returned to the stack below, which
     * keeps Identify Time, answers Identify Query and sends the response. */
    if (cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_IDENTIFY &&
        !cmd_info->is_common_command &&
        cmd_info->addr_data.common_data.dst_endpoint == ZIGBEE_ENDPOINT_ID) {
        const uint8_t *payload = (const uint8_t *)zb_buf_begin(bufid);
        size_t payload_len = zb_buf_len(bufid);
        uint16_t seconds = 0;
        uint8_t effect_id = 0;

        if (cmd_info->cmd_id == ESP_ZB_ZCL_CMD_IDENTIFY_IDENTIFY_ID &&
            zb_identify_parse_time(payload, payload_len, &seconds)) {
            if (seconds > 0) {
                identify_start((uint32_t)seconds * 1000u);
            } else {
                identify_timed_off("identify time zero");
            }
        } else if (cmd_info->cmd_id == ESP_ZB_ZCL_CMD_IDENTIFY_TRIGGER_EFFECT_ID &&
                   zb_identify_parse_effect(payload, payload_len, &effect_id)) {
            portENTER_CRITICAL(&s_identify_mux);
            zb_identify_kind_t before = s_identify.kind;
            bool known = zb_identify_trigger(&s_identify, effect_id, identify_now_ms());
            zb_identify_kind_t kind = s_identify.kind;
            portEXIT_CRITICAL(&s_identify_mux);
            /* The timed Identify is gone, so its countdown has nothing to time
             * and Identify Query should not report it. */
            if (before == ZB_IDENTIFY_TIMED && kind != ZB_IDENTIFY_TIMED) {
                identify_clear_time_attr();
            }
            ESP_LOGI(TAG, "Identify effect 0x%02x: %s, now showing %s",
                     effect_id, known ? "applied" : "unknown",
                     zb_identify_kind_name(kind));
        }
    }

    /* Intercept Level Control and Color Control commands to parse transition_time.
     * Cluster-specific commands only: a general (profile-wide) command such as
     * Read Attributes also carries cmd_id 0x00 on these clusters, and used to be
     * parsed as MoveToLevel — a coordinator poll either cleared a pending
     * transition or read attribute IDs as a transition time (a read of
     * [0x0000, 0x0011] parsed as 4352 tenths), which the next level change
     * inside the 150 ms window then applied to the LEDs. Seen on the bench as
     * "cluster_id=0x0008, cmd_id=0x00, common=1" frames during a ramp. */
    if ((cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL ||
         cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL) &&
        !cmd_info->is_common_command &&
        cmd_info->addr_data.common_data.dst_endpoint == ZIGBEE_ENDPOINT_ID) {
        
        uint8_t *payload = (uint8_t *)zb_buf_begin(bufid);
        uint8_t payload_len = zb_buf_len(bufid);
        if (cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL) {
            /* ZB-10: every Level command decides it — a Move, Step or Stop
             * after a fade to zero leaves a level the user chose. */
            s_fading_to_zero = zb_level_cmd_fades_to_zero(cmd_info->cmd_id,
                                                          payload, payload_len);
        }
        /* ZB-03/ZB-04: the payload offsets and the ×100 live in the
         * host-tested zb_transition_parse.c. */
        s_transition_time_ms = zb_parse_transition_time_ms(
            cmd_info->cluster_id, cmd_info->cmd_id, payload, payload_len, 0);
        if (s_transition_time_ms > 0) {
            s_transition_set_tick = xTaskGetTickCount();
            ESP_LOGI(TAG, "ZCL Transition parsed: %" PRIu32 " ms", s_transition_time_ms);
        } else {
            s_transition_set_tick = 0;
        }
    }

    /* ZB-14 (REQ §3.4): Reject ZCL Scenes cluster modification commands
     * (AddScene 0x00, RemoveScene 0x02, RemoveAllScenes 0x03, StoreScene 0x04,
     * EnhancedAddScene 0x40, CopyScene 0x42) with UNSUP_CLUST_CMD (0x81) so
     * ZBOSS does not mutate its internal scene table and reply SUCCESS while
     * Scenes 1–6 remain read-only factory presets. */
    if (cmd_info->addr_data.common_data.dst_endpoint == ZIGBEE_ENDPOINT_ID &&
        zb_is_unsupported_scenes_mod_cmd(cmd_info->cluster_id,
                                         cmd_info->cmd_id,
                                         cmd_info->is_common_command)) {
        ESP_LOGW(TAG, "Rejecting unsupported Scenes modification cmd 0x%02X (REQ §3.4)",
                 cmd_info->cmd_id);
        zb_zcl_send_default_handler(bufid, cmd_info, ESP_ZB_ZCL_STATUS_UNSUP_CLUST_CMD);
        return true;
    }

    /* Intercept Scenes cluster (0x0005) Recall Scene (0x05) command */
    if (cmd_info->cluster_id == ESP_ZB_ZCL_CLUSTER_ID_SCENES && 
        !cmd_info->is_common_command &&
        cmd_info->cmd_id == 0x05 && 
        cmd_info->addr_data.common_data.dst_endpoint == ZIGBEE_ENDPOINT_ID) {
        
        uint8_t *payload = (uint8_t *)zb_buf_begin(bufid);
        uint8_t payload_len = zb_buf_len(bufid);

        ESP_LOGI(TAG, "Raw Recall Scene command intercepted! Payload len: %d", payload_len);
        if (payload_len >= 3) {
            uint16_t group_id = payload[0] | (payload[1] << 8);
            uint8_t scene_id = payload[2];
            ESP_LOGI(TAG, "Raw Recall Scene: Group=0x%04x Scene=%d", group_id, scene_id);

            esp_err_t act = zb_recall_scene(scene_id);
            /* BUG-236: answering SUCCESS to a recall we did not perform is
             * what kept the coordinator (and the test) in the dark. */
            zb_zcl_send_default_handler(bufid, cmd_info,
                act == ESP_OK            ? ESP_ZB_ZCL_STATUS_SUCCESS :
                act == ESP_ERR_NOT_FOUND ? ESP_ZB_ZCL_STATUS_NOT_FOUND :
                                           ESP_ZB_ZCL_STATUS_FAIL);
            return true; /* Handled */
        }
    }

    return false; /* Let the stack handle other commands */
}

/* =========================================================================
 * OTA client arming (BUG-311)
 *
 * Zigbee OTA is DEVICE-INITIATED: the coordinator offers an image only in
 * reply to the client's QueryNextImage. In esp-zigbee-lib 1.5 (ZBOSS) the
 * OTA Upgrade client does not run that query cycle on its own — the
 * CLIENT_DATA attribute in zigbee_create_endpoint only PARAMETERISES it
 * (timer_query, max block size). The stack's own first-join discovery
 * proved unreliable on the bench, and nothing at all restarts the cycle
 * after a reboot: a lamp that lost power stopped checking for updates
 * until it was re-paired (2026-09-06: seven cold/warm boots, zero queries
 * on the coordinator's frame log while nine other devices queried on
 * schedule). The esp-zigbee-sdk ota_client example arms the client from
 * the application, and so do we, on every path that ends with the device
 * joined: STEERING success (first join) and DEVICE_REBOOT on a network we
 * already belong to.
 *
 *   1. ZDO Match Descriptor for the OTA Upgrade cluster (server role)
 *      against the coordinator — ZHA and Zigbee2MQTT both serve OTA from
 *      the coordinator's endpoint. Unicast, so exactly one answer.
 *   2. On success: esp_zb_ota_upgrade_client_query_interval_set() to the
 *      cadence below, then esp_zb_ota_upgrade_client_query_image_req()
 *      to the discovered server — the immediate query plus the periodic
 *      cycle behind it.
 *   3. On failure (no server, timeout, stack busy): retry with backoff
 *      (zb_ota_discovery_retry_ms — pure, host-tested), capped so a
 *      coordinator with no OTA server costs one frame an hour at most.
 * ========================================================================= */

/* Query cadence in MINUTES — one source for both the CLIENT_DATA attribute
 * (timer_query) and the runtime interval set. esp_zigbee_zcl_ota.h:
 * "Default Frequency request server about new upgrade file (minutes)".
 * The SDK default is 24*60 — a full day — and shipped firmware keeps it:
 * collapsing this to a number would make EVERY customer lamp query its
 * coordinator that often, forever (test_zb_ota_query_timer.py pins this).
 * Bench builds ask every minute so the coordinator-driven suite
 * (BUG-278 ZB-OTA-01…04) can observe an offer inside a test window. */
#if CONFIG_SMARTLAMP_TEST_API
#define OTA_QUERY_INTERVAL_MINUTES  1
#else
#define OTA_QUERY_INTERVAL_MINUTES  ESP_ZB_ZCL_OTA_UPGRADE_QUERY_TIMER_COUNT_DEF
#endif

/* Let the join/reboot settle (TCLK update, device announce, the
 * coordinator's own post-join reads) before the first ZDO request. */
#define OTA_DISCOVERY_INITIAL_DELAY_MS  5000

static unsigned s_ota_discovery_attempt = 0;

/* Consecutive network-steering failures since boot or the last join
 * (BUG-348). Steering retries every second, so the persistent line is
 * written for the first failure and then once a minute — at one line a
 * second the 2 KB RAM ring would hold nothing else within half a minute. */
static unsigned s_steering_failures = 0;
#define STEERING_LOG_EVERY  60u

static void zb_ota_discover_server_cb(uint8_t param);

static void zb_ota_schedule_discovery(uint32_t delay_ms)
{
    esp_zb_scheduler_alarm_cancel(zb_ota_discover_server_cb, 0);
    esp_zb_scheduler_alarm(zb_ota_discover_server_cb, 0, delay_ms);
}

/* `status` is whatever code the failing step produced (a ZDP status or an
 * esp_err_t; 0 where there is none). BUG-348: this used to be serial-only, so
 * a lamp that never found an OTA server left nothing in the event log. The
 * persistent line follows zb_ota_discovery_should_log() — the first failure,
 * the first retry at the one-hour cap, then daily. */
static void zb_ota_discovery_failed(const char *why, int status)
{
    unsigned attempt = s_ota_discovery_attempt;
    uint32_t delay_ms = zb_ota_discovery_retry_ms(attempt);
    if (s_ota_discovery_attempt < UINT_MAX) {
        s_ota_discovery_attempt++;
    }
    ESP_LOGW(TAG, "OTA server discovery: %s (0x%x) — retry in %" PRIu32 " s (attempt %u)",
             why, (unsigned)status, delay_ms / 1000, s_ota_discovery_attempt);
    if (zb_ota_discovery_should_log(attempt)) {
        event_log_write("ota", "Zigbee OTA discovery failed: %s (0x%x), attempt %u, "
                        "retry in %" PRIu32 " s", why, (unsigned)status,
                        attempt + 1, delay_ms / 1000);
    }
    zb_ota_schedule_discovery(delay_ms);
}

/** Match Descriptor answer: the coordinator's OTA server endpoint, or a
 *  ZDP failure/timeout. Runs in the Zigbee task (lock held). */
static void zb_ota_server_found_cb(esp_zb_zdp_status_t zdo_status, uint16_t addr,
                                   uint8_t endpoint, void *user_ctx)
{
    (void)user_ctx;
    if (zdo_status != ESP_ZB_ZDP_STATUS_SUCCESS) {
        zb_ota_discovery_failed("no OTA server answered the Match Descriptor",
                                (int)zdo_status);
        return;
    }
    s_ota_discovery_attempt = 0;
    esp_err_t ierr = esp_zb_ota_upgrade_client_query_interval_set(
        ZIGBEE_ENDPOINT_ID, OTA_QUERY_INTERVAL_MINUTES);
    /* SDK header names the parameters (server_ep, server_addr) but types
     * them (uint16_t, uint8_t): the first IS the address, the second the
     * endpoint — the SDK's own ota_client example passes (addr, endpoint). */
    esp_err_t qerr = esp_zb_ota_upgrade_client_query_image_req(addr, endpoint);
    if (ierr != ESP_OK || qerr != ESP_OK) {
        ESP_LOGW(TAG, "OTA client arm failed (interval %s, query %s)",
                 esp_err_to_name(ierr), esp_err_to_name(qerr));
        /* BUG-348: two different stack calls — say which one refused. */
        if (qerr != ESP_OK) {
            zb_ota_discovery_failed("query image request refused by the stack", qerr);
        } else {
            zb_ota_discovery_failed("query interval refused by the stack", ierr);
        }
        return;
    }
    ESP_LOGI(TAG, "OTA client armed: server 0x%04x ep%u, query now and every %u min",
             addr, endpoint, (unsigned)OTA_QUERY_INTERVAL_MINUTES);
    event_log_write("ota", "Zigbee OTA client armed: server 0x%04x ep%u", addr, endpoint);
}

/** Scheduler-alarm body: find the OTA server. Runs in the Zigbee task. */
static void zb_ota_discover_server_cb(uint8_t param)
{
    (void)param;
    if (!esp_zb_bdb_dev_joined()) {
        zb_ota_discovery_failed("not joined", 0);
        return;
    }
    static uint16_t cluster_list[] = { ESP_ZB_ZCL_CLUSTER_ID_OTA_UPGRADE };
    esp_zb_zdo_match_desc_req_param_t req = {
        .dst_nwk_addr = 0x0000,
        .addr_of_interest = 0x0000,
        .profile_id = ESP_ZB_AF_HA_PROFILE_ID,
        .num_in_clusters = 1,
        .num_out_clusters = 0,
        .cluster_list = cluster_list,
    };
    esp_err_t err = esp_zb_zdo_match_cluster(&req, zb_ota_server_found_cb, NULL);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Match Descriptor request failed: %s", esp_err_to_name(err));
        zb_ota_discovery_failed("Match Descriptor request not sent", err);
    }
}

/** (Re)arm the OTA client. Called from the signal handler on every path
 *  that ends joined; safe to call again (a pending discovery is replaced). */
static void zb_ota_arm_client(const char *reason)
{
    s_ota_discovery_attempt = 0;
    ESP_LOGI(TAG, "OTA client: discovering server after %s in %u s",
             reason, OTA_DISCOVERY_INITIAL_DELAY_MS / 1000);
    zb_ota_schedule_discovery(OTA_DISCOVERY_INITIAL_DELAY_MS);
}

/**
 * Zigbee BDB (Base Device Behavior) callback.
 * Handles network steering completion.
 */
static void bdb_start_top_level_commissioning_cb(uint8_t mode_mask)
{
    ESP_ERROR_CHECK(esp_zb_bdb_start_top_level_commissioning(mode_mask));
}

static void success_wipe_task(void *pvParameters)
{
    /* ZB-17 (REQ §6.1): the celebration is for the first connection only.
     * The contract is "anything but 0 celebrates": the setup portal writes
     * NVS_KEY_FIRST_CONNECT=1 after a verified firmware download
     * (portal_download_verified_cb) and nothing on its plain Zigbee path
     * (that writes only conn_err), so on the first join the key is 1 or
     * missing, we celebrate, and we write 0 here. The portal never writes 0.
     * Without the 0, a reboot whose rejoin fails and falls back to steering
     * replayed the wipe. */
    bool already_completed_first_connect = false;
    {
        nvs_handle_t dev_h;
        if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &dev_h) == ESP_OK) {
            uint8_t first_conn = 1;
            if (nvs_get_u8(dev_h, NVS_KEY_FIRST_CONNECT, &first_conn) == ESP_OK &&
                first_conn == 0) {
                already_completed_first_connect = true;
            } else {
                nvs_set_u8(dev_h, NVS_KEY_FIRST_CONNECT, 0);
                nvs_commit(dev_h);
            }
            nvs_close(dev_h);
        }
    }

    if (already_completed_first_connect) {
        ESP_LOGI(TAG, "First-connect wipe already completed in NVS — skipping");
        vTaskDelete(NULL);
        return;
    }

    /* Guard: defer all ZCL → effects engine updates while animating */
    s_has_post_wipe_state = false;
    s_animation_active = true;

    /* Pause the effects engine render task so it doesn't fight the animation */
    effects_engine_stop();

    /* Play the celebration wipe (shared library, blocking) */
    demo_animation_first_connect_wipe(s_led_strip, NUM_LEDS);
    
    /* Resume effects engine */
    effects_engine_start();

    /* Clear guard and apply whatever state the hub sent during the animation
     * (ZB-09). The attribute callback that fills the cache runs on the Zigbee
     * task under the stack's lock; holding it here makes clearing the guard
     * and reading the cache one step, so no command lands in between. If the
     * lock is busy, hand off without it as before. */
    bool locked = esp_zb_lock_acquire(pdMS_TO_TICKS(ZB_LOCK_TIMEOUT_MS));
    s_animation_active = false;
    if (s_has_post_wipe_state) {
        effects_state_t cached = s_post_wipe_state;
        s_has_post_wipe_state = false;
        light_apply_state_over(&cached);
    } else {
        light_apply_state();
    }
    if (locked) {
        esp_zb_lock_release();
    }

    ESP_LOGI(TAG, "Success wipe complete — live ZCL control restored");
    vTaskDelete(NULL);
}

static void report_attribute_onoff_cb(uint8_t param)
{
    report_attribute(ESP_ZB_ZCL_CLUSTER_ID_ON_OFF, ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID);
}

/* ZB-11: runs on the Zigbee task, a second after the leave was logged so the
 * event-log writer task can put the line on flash before the restart. */
static void zb_leave_factory_reset_cb(uint8_t param)
{
    (void)param;
    esp_zb_factory_reset();
}

void esp_zb_app_signal_handler(esp_zb_app_signal_t *signal_struct)
{
    uint32_t *p_sg_p     = signal_struct->p_app_signal;
    esp_err_t err_status = signal_struct->esp_err_status;
    esp_zb_app_signal_type_t sig_type = *p_sg_p;

    switch (sig_type) {
        case ESP_ZB_ZDO_SIGNAL_PRODUCTION_CONFIG_READY:
            /* BUG-287: publish OUR manufacturer code in the node descriptor.
             *
             * This is a DIFFERENT field from the OTA cluster's
             * ota_upgrade_manufacturer (zigbee_create_endpoint) and from the
             * Basic cluster's ManufacturerName string. Left unset it reports
             * ZB_MANUFACTURER_CODE_DSR (0x1234) — the ZBOSS stack author's
             * placeholder, shared with every unconfigured ZBOSS device — while
             * every image we publish is keyed to 0xFA2C. Coordinators match an
             * OTA offer against the NODE DESCRIPTOR, so with the two disagreeing
             * no coordinator can ever offer this device our firmware.
             *
             * The SDK requires the call to happen in this signal
             * (esp_zigbee_core.h). Deliberately NOT gated on err_status: the
             * signal arrives as ESP_FAIL on our hardware because we ship no
             * production-config blob in zb_fct, and gating would silently skip
             * the call and leave 0x1234 in place. Verified on the bench —
             * "ZDO Config Ready (0x17), status: ESP_FAIL" at 458 ms, ahead of
             * SKIP_STARTUP and therefore ahead of commissioning. */
            esp_zb_set_node_descriptor_manufacturer_code(ALURIX_ZB_MANUFACTURER_CODE);
            ESP_LOGI(TAG, "Node descriptor manufacturer code set to 0x%04X (status: %s)",
                     ALURIX_ZB_MANUFACTURER_CODE, esp_err_to_name(err_status));
            event_log_write("zigbee", "Node descriptor manufacturer code applied");
            break;

        case ESP_ZB_ZDO_SIGNAL_SKIP_STARTUP:
            ESP_LOGI(TAG, "Zigbee stack initialized");
            esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_INITIALIZATION);
            break;

        case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
        case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT:
            if (err_status == ESP_OK) {
                /* StartUpOnOff was ALREADY applied to the lamp in app_main —
                 * before the first frame was rendered (BUG-245). This handler
                 * only (a) mirrors the persisted value into the ZBOSS RAM
                 * database and (b) tells the coordinator about the resulting
                 * On/Off state when the policy overrode the saved one.
                 * (Re-applying it here would double-toggle 0x02, and applying
                 * it here for the first time is what used to flash the lamp.) */
                /* NVS holds the canonical policy (BUG-246); the cluster
                 * speaks ZCL, so convert on the way in. Absent = restore
                 * = ZCL 0xFF. */
                uint8_t stored_policy = (uint8_t)LAMP_BOOT_POWER_RESTORE;
                nvs_handle_t dev_cfg;
                if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &dev_cfg) == ESP_OK) {
                    nvs_get_u8(dev_cfg, NVS_KEY_BOOT_POWER, &stored_policy);
                    nvs_close(dev_cfg);
                }
                uint8_t startup_val = lamp_boot_power_to_zcl_startup(
                    lamp_boot_power_from_canonical(stored_policy));

                /* Synchronize back to the ZBOSS RAM database so the stack is in sync */
                esp_zb_zcl_set_attribute_val(
                    ZIGBEE_ENDPOINT_ID,
                    ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,
                    ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
                    ESP_ZB_ZCL_ATTR_ON_OFF_START_UP_ON_OFF,
                    &startup_val,
                    false);

                if (s_boot_power != LAMP_BOOT_POWER_RESTORE) {
                    ESP_LOGI(TAG, "StartUpOnOff (%s) applied at boot: %s",
                             lamp_boot_power_name(s_boot_power), s_light_on ? "ON" : "OFF");

                    /* Schedule an unsolicited attribute report so the coordinator learns of this change */
                    esp_zb_scheduler_alarm(
                        (esp_zb_callback_t)report_attribute_onoff_cb,
                        0, 2000);  // 2s delay to let the stack fully initialize
                } else {
                    ESP_LOGI(TAG, "StartUpOnOff: Restore Previous State (active=%s)", s_light_on ? "ON" : "OFF");
                }

                    /* Bug fix (defense-in-depth): detect on=true / level=0
                     * inconsistency left by a previous crash or unclean shutdown.
                     * Only level == 0 is inconsistent (ZB-10: levels 1..9 are
                     * valid low-brightness states). */
                    if (s_light_on && s_light_level == 0) {
                        uint8_t restore = (s_last_nonzero_level >= MIN_RESTORE_LEVEL)
                                        ? s_last_nonzero_level : 254;
                        ESP_LOGW(TAG, "Boot consistency fix: on=true but level=%d, "
                                 "restoring to %d", s_light_level, restore);
                        event_log_write("boot", "Consistency fix: lvl=%d->%d",
                                        s_light_level, restore);
                        s_light_level = restore;
                        light_apply_state();
                    }

                    /* Sync back to standard ZCL OnOff attribute in all cases */
                    esp_zb_zcl_set_attribute_val(
                        ZIGBEE_ENDPOINT_ID,
                        ESP_ZB_ZCL_CLUSTER_ID_ON_OFF,
                        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
                        ESP_ZB_ZCL_ATTR_ON_OFF_ON_OFF_ID,
                        &s_light_on,
                        false);

                    /* Sync back Level Control attribute in all cases */
                    /* BUG-92: If lamp boots in OFF state (s_light_level == 0), initialize ZCL database CurrentLevel
                     * to s_last_nonzero_level (last active level) instead of 0. Level Control CurrentLevel must 
                     * represent active non-zero brightness when off, keeping coordinator in sync. */
                    uint8_t zcl_startup_level = (s_light_level > 0) ? s_light_level : s_last_nonzero_level;
                    esp_zb_zcl_set_attribute_val(
                        ZIGBEE_ENDPOINT_ID,
                        ESP_ZB_ZCL_CLUSTER_ID_LEVEL_CONTROL,
                        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
                        ESP_ZB_ZCL_ATTR_LEVEL_CONTROL_CURRENT_LEVEL_ID,
                        &zcl_startup_level,
                        false);

                    /* ZB-15: Sync Color Control cluster attributes (ColorMode,
                     * EnhancedColorMode, ColorTemperatureMireds / CurrentHue+CurrentSaturation)
                     * from the NVS-restored effects engine state so coordinator
                     * reads after boot match the actual LED color/mode. */
                    effects_state_t boot_fx_state;
                    effects_engine_get_state(&boot_fx_state);
                    sync_zcl_color_from_state(&boot_fx_state, false);

                if (esp_zb_bdb_is_factory_new()) {
                    ESP_LOGI(TAG, "Device started — initiating network steering");
                    esp_zb_bdb_start_top_level_commissioning(ESP_ZB_BDB_MODE_NETWORK_STEERING);
                } else {
                    ESP_LOGI(TAG, "Device rebooted — already joined to network");
                    s_status_led_active = false;
                    /* BUG-311: nothing in the stack restarts the OTA query
                     * cycle after a reboot — a lamp that lost power would
                     * never check for updates again until re-paired. */
                    zb_ota_arm_client("reboot");
                }
            } else {
                ESP_LOGW(TAG, "Device start failed (status: %s), retrying...",
                         esp_err_to_name(err_status));
                esp_zb_scheduler_alarm(
                    (esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                    ESP_ZB_BDB_MODE_NETWORK_STEERING, 1000);
            }
            break;

        case ESP_ZB_BDB_SIGNAL_STEERING:
            if (err_status == ESP_OK) {
                esp_zb_ieee_addr_t extended_pan_id;
                esp_zb_get_extended_pan_id(extended_pan_id);
                ESP_LOGI(TAG, "Joined network! PAN ID: 0x%04hx, ExtPAN: "
                         "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x, Channel: %d",
                         esp_zb_get_pan_id(),
                         extended_pan_id[7], extended_pan_id[6], extended_pan_id[5],
                         extended_pan_id[4], extended_pan_id[3], extended_pan_id[2],
                         extended_pan_id[1], extended_pan_id[0],
                         esp_zb_get_current_channel());
                /* Network joined — stop status LED blinking */
                s_status_led_active = false;
                s_steering_failures = 0;
                event_log_write("zigbee", "Network joined: PAN=0x%04hx Ch=%d",
                                esp_zb_get_pan_id(), esp_zb_get_current_channel());
                /* BUG-311: start the OTA query cycle ourselves — the stack's
                 * first-join discovery is not something to rely on. */
                zb_ota_arm_client("join");
                
                /* Trigger success wipe animation once */
                static bool wipe_done = false;
                if (!wipe_done) {
                    wipe_done = true;
                    xTaskCreate(success_wipe_task, "wipe_anim", 4096, NULL, 5, NULL);
                }
            } else {
                if (s_steering_failures < UINT_MAX) {
                    s_steering_failures++;
                }
                ESP_LOGW(TAG, "Network steering failed (status: %s), retrying...",
                         esp_err_to_name(err_status));
                /* BUG-348: the status was on serial only, so every won't-join
                 * report carried the same line. */
                if (s_steering_failures == 1 ||
                    s_steering_failures % STEERING_LOG_EVERY == 0) {
                    char es[LAMP_ERR_STR_LEN];
                    event_log_write("zigbee", "Network steering failed: %s, "
                                    "attempt %u, retrying",
                                    lamp_err_str(err_status, es, sizeof(es)),
                                    s_steering_failures);
                }
                esp_zb_scheduler_alarm(
                    (esp_zb_callback_t)bdb_start_top_level_commissioning_cb,
                    ESP_ZB_BDB_MODE_NETWORK_STEERING, 1000);
            }
            break;

        case ESP_ZB_ZDO_SIGNAL_LEAVE: {
            /* ZB-11: the lamp was removed in ZHA/Z2M (Mgmt_Leave_req), or
             * told to leave and rejoin. Without rejoin it must become
             * pairable again: clear the Zigbee store and restart, which boots
             * it factory-new into steering with the status LED blinking — the
             * same handling as Espressif's Arduino Zigbee core. That erases
             * zb_storage only; presets, enclosure, boot power and the rest of
             * NVS/LittleFS are untouched (the 10 s hold is the full reset).
             * With rejoin the network data stays and the lamp is not
             * restarted (a restart would re-apply the boot power policy);
             * only log it. */
            const esp_zb_zdo_signal_leave_params_t *leave_params =
                (const esp_zb_zdo_signal_leave_params_t *)esp_zb_app_signal_get_params(p_sg_p);
            uint8_t leave_type = leave_params ? leave_params->leave_type
                                              : ESP_ZB_NWK_LEAVE_TYPE_RESET;
            bool rejoin = (leave_type == ESP_ZB_NWK_LEAVE_TYPE_REJOIN);
            if (err_status != ESP_OK) {
                /* The leave did not happen; the lamp is still on its network. */
                ESP_LOGW(TAG, "Leave signal with status %s — ignored",
                         esp_err_to_name(err_status));
                break;
            }
            ESP_LOGW(TAG, "Left Zigbee network (%s)", rejoin ? "rejoin" : "no rejoin");
            event_log_write("zigbee", "Network left: %s",
                            rejoin ? "rejoin requested" : "removed, re-entering pairing");
            if (!rejoin) {
                s_status_led_active = true;
                esp_zb_scheduler_alarm(zb_leave_factory_reset_cb, 0, 1000);
            }
            break;
        }

        default:
            ESP_LOGI(TAG, "ZDO signal: %s (0x%x), status: %s",
                     esp_zb_zdo_signal_to_string(sig_type), sig_type,
                     esp_err_to_name(err_status));
            break;
    }

    /* ZB-08 / ZB-18: Start 1 Hz slow-blink status LED only when steering
     * begins (factory-new or reboot fallback), and sync the shared status_led
     * driver with s_status_led_active after every signal. */
    if ((sig_type == ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START ||
         sig_type == ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT) &&
        (err_status != ESP_OK || esp_zb_bdb_is_factory_new())) {
        s_status_led_active = true;
    }
    zb_status_led_sync();
}

/**
 * Create the Zigbee HA Dimmable Light endpoint with all required clusters.
 */
static void zigbee_create_endpoint(void)
{
    esp_zb_color_dimmable_light_cfg_t light_cfg = ESP_ZB_DEFAULT_COLOR_DIMMABLE_LIGHT_CONFIG();
    /* Advertise HS (bit 0) + XY (bit 3) + CT (bit 4) = 0x19 */
    light_cfg.color_cfg.color_capabilities = 0x19;

    /* --- Create endpoint --- */
    esp_zb_ep_list_t *ep_list = esp_zb_color_dimmable_light_ep_create(ZIGBEE_ENDPOINT_ID, &light_cfg);

    /* --- Customize Basic Cluster --- */
    esp_zb_cluster_list_t *cluster_list = esp_zb_ep_list_get_ep(ep_list, ZIGBEE_ENDPOINT_ID);
    esp_zb_attribute_list_t *basic_cluster = esp_zb_cluster_list_get_cluster(cluster_list, ESP_ZB_ZCL_CLUSTER_ID_BASIC, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    static char manufacturer[] = MANUFACTURER_NAME;
    esp_zb_basic_cluster_add_attr(basic_cluster, ESP_ZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, manufacturer);
    
    static char model[] = MODEL_IDENTIFIER;
    esp_zb_basic_cluster_add_attr(basic_cluster, ESP_ZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, model);

    /* --- Prepare SWBuildID Attribute --- */
    /* ZCL string is a Pascal string (first byte is length). Max 16 chars for SWBuildID in most hubs. */
    static char sw_build_id[17] = {0};
    size_t fw_len = strlen(FIRMWARE_VERSION);
    if (fw_len > 16) fw_len = 16;
    sw_build_id[0] = (char)fw_len;
    memcpy(&sw_build_id[1], FIRMWARE_VERSION, fw_len);

    esp_err_t err;
    
    err = esp_zb_basic_cluster_add_attr(basic_cluster, ESP_ZB_ZCL_ATTR_BASIC_SW_BUILD_ID, sw_build_id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add SWBuildID attr: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "Successfully added SWBuildID attr");
    }

    /* No custom attributes are exposed on Basic (REQ §4.3, §5.3): the enclosure
     * profile is chosen during onboarding and read from NVS at boot. */

    /* --- Customize On/Off Cluster: Add StartUpOnOff (§9.2) --- */
    esp_zb_attribute_list_t *onoff_cluster = esp_zb_cluster_list_get_cluster(
        cluster_list, ESP_ZB_ZCL_CLUSTER_ID_ON_OFF, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
    static uint8_t startup_on_off = 0xFF; /* 0xFF = Restore Previous State in ZCL */
    nvs_handle_t dev_cfg;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &dev_cfg) == ESP_OK) {
        /* BUG-246: NVS holds the canonical lamp_boot_power_t value; the
         * attribute is seeded with its ZCL spelling (absent = restore = 0xFF). */
        uint8_t stored_policy = (uint8_t)LAMP_BOOT_POWER_RESTORE;
        nvs_get_u8(dev_cfg, NVS_KEY_BOOT_POWER, &stored_policy);
        nvs_close(dev_cfg);
        startup_on_off = lamp_boot_power_to_zcl_startup(
            lamp_boot_power_from_canonical(stored_policy));
        ESP_LOGI(TAG, "Loaded StartUpOnOff from NVS: 0x%02X", startup_on_off);
    }
    esp_zb_on_off_cluster_add_attr(onoff_cluster, ESP_ZB_ZCL_ATTR_ON_OFF_START_UP_ON_OFF, &startup_on_off);



    /* --- Customize Color Control Cluster: Set capabilities & CT range --- */
    esp_zb_attribute_list_t *color_cluster = esp_zb_cluster_list_get_cluster(
        cluster_list, ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
        
    /* Add the Color Temperature attribute itself, which the default config omits */
    static uint16_t ct_current = CT_MIRED_MAX; /* 333 mireds = 3000K (pure warm white die) default */
    esp_zb_color_control_cluster_add_attr(color_cluster, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMPERATURE_ID, &ct_current);
    
    static uint16_t ct_min = CT_MIRED_MIN; /* 153 = 6500K */
    static uint16_t ct_max = CT_MIRED_MAX; /* 333 = 3000K (native WW die) */
    esp_zb_color_control_cluster_add_attr(color_cluster, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MIN_MIREDS_ID, &ct_min);
    esp_zb_color_control_cluster_add_attr(color_cluster, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_TEMP_PHYSICAL_MAX_MIREDS_ID, &ct_max);

    /* Add Current Hue and Current Saturation attributes (omitted by default config) */
    static uint8_t hue_current = 0;
    static uint8_t sat_current = 0;
    esp_zb_color_control_cluster_add_attr(color_cluster, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_HUE_ID, &hue_current);
    esp_zb_color_control_cluster_add_attr(color_cluster, ESP_ZB_ZCL_ATTR_COLOR_CONTROL_CURRENT_SATURATION_ID, &sat_current);

    /* --- Add Temperature Measurement Cluster (§5.3 — PCB temperature) --- */
    esp_zb_temperature_meas_cluster_cfg_t temp_cfg = {
        .measured_value = 2500,   /* 25.00°C × 100 */
        .min_value      = -4000,  /* -40.00°C */
        .max_value      = 12500,  /* 125.00°C */
    };
    esp_zb_attribute_list_t *temp_cluster = esp_zb_temperature_meas_cluster_create(&temp_cfg);
    esp_zb_cluster_list_add_temperature_meas_cluster(cluster_list, temp_cluster, ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);

    /* --- Add OTA Upgrade Cluster (Client Role) — BUG-153/BUG-154/BUG-14 ---
     * Identity comes from zb_identity.h (permanent, §3.4/D8.2); the running
     * currentFileVersion is the tag-derived packed version (D1.4) so
     * coordinators compare offers against what actually runs. */
    esp_zb_ota_cluster_cfg_t ota_cluster_cfg = {
        .ota_upgrade_file_version = FIRMWARE_VERSION_PACKED,
        .ota_upgrade_manufacturer = ALURIX_ZB_MANUFACTURER_CODE,
        .ota_upgrade_image_type = ZB_RUNNING_IMAGE_TYPE,   /* BUG-314 */
        .ota_min_block_reque = 0,
        .ota_upgrade_file_offset = 0,
        .ota_upgrade_downloaded_file_ver = FIRMWARE_VERSION_PACKED,
        .ota_image_upgrade_status = ESP_ZB_ZCL_OTA_UPGRADE_IMAGE_STATUS_DEF_VALUE,
    };
    esp_zb_attribute_list_t *ota_cluster = esp_zb_ota_cluster_create(&ota_cluster_cfg);
    /* Client variable set + server discovery attributes (the esp-zigbee-sdk
     * ota_client pattern): without CLIENT_DATA the ZBOSS client has no query
     * timer or max block size and never participates in a transfer. */
    /* timer_query is in MINUTES and is only the PARAMETER of the query
     * cycle — the cycle itself is started by zb_ota_arm_client() once the
     * device is joined (BUG-311). OTA_QUERY_INTERVAL_MINUTES is the single
     * source for both (24 h shipped, 1 min under CONFIG_SMARTLAMP_TEST_API
     * for the BUG-278 suite). */
    static esp_zb_zcl_ota_upgrade_client_variable_t ota_client_variable = {
        .timer_query = OTA_QUERY_INTERVAL_MINUTES,
        .hw_version = ALURIX_ZB_HW_VERSION,
        .max_data_size = 223,   /* max ASDU-friendly block payload */
    };
    static uint16_t ota_server_addr = ESP_ZB_ZCL_OTA_UPGRADE_SERVER_ADDR_DEF_VALUE;
    static uint8_t  ota_server_ep = ESP_ZB_ZCL_OTA_UPGRADE_SERVER_ENDPOINT_DEF_VALUE;
    ESP_ERROR_CHECK(esp_zb_ota_cluster_add_attr(ota_cluster,
        ESP_ZB_ZCL_ATTR_OTA_UPGRADE_CLIENT_DATA_ID, &ota_client_variable));
    ESP_ERROR_CHECK(esp_zb_ota_cluster_add_attr(ota_cluster,
        ESP_ZB_ZCL_ATTR_OTA_UPGRADE_SERVER_ADDR_ID, &ota_server_addr));
    ESP_ERROR_CHECK(esp_zb_ota_cluster_add_attr(ota_cluster,
        ESP_ZB_ZCL_ATTR_OTA_UPGRADE_SERVER_ENDPOINT_ID, &ota_server_ep));
    esp_zb_cluster_list_add_ota_cluster(cluster_list, ota_cluster, ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE);

    /* --- Register endpoint --- */
    esp_zb_device_register(ep_list);



    /* --- Override Default Color Mode to Color Temperature --- */
    /* The default ZCL spec initializes Color Mode to 0x01 (XY). We override it here
       so the device defaults to using the physical warm white die (CT mode). */
    uint8_t default_color_mode = 0x02; /* Color Temperature */
    esp_zb_zcl_set_attribute_val(ZIGBEE_ENDPOINT_ID, 
                                 ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, 
                                 ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, 
                                 ESP_ZB_ZCL_ATTR_COLOR_CONTROL_COLOR_MODE_ID, 
                                 &default_color_mode, false);
    esp_zb_zcl_set_attribute_val(ZIGBEE_ENDPOINT_ID, 
                                 ESP_ZB_ZCL_CLUSTER_ID_COLOR_CONTROL, 
                                 ESP_ZB_ZCL_CLUSTER_SERVER_ROLE, 
                                 ESP_ZB_ZCL_ATTR_COLOR_CONTROL_ENHANCED_COLOR_MODE_ID, 
                                 &default_color_mode, false);


}

static void temp_report_cb(uint8_t param);

/**
 * Main Zigbee task — runs the Zigbee stack main loop.
 * Must run on its own task (Zigbee stack requirement).
 */
static void zigbee_task(void *pvParameters)
{
    /* Zigbee platform config */
    esp_zb_platform_config_t zb_platform_cfg = {
        .radio_config = {
            .radio_mode = ZB_RADIO_MODE_NATIVE,
        },
        .host_config = {
            .host_connection_mode = ZB_HOST_CONNECTION_MODE_NONE,
        },
    };
    ESP_ERROR_CHECK(esp_zb_platform_config(&zb_platform_cfg));

    /* Initialize Zigbee stack as Router */
    esp_zb_cfg_t zb_cfg = {
        .esp_zb_role           = ESP_ZB_DEVICE_TYPE_ROUTER,
        .install_code_policy   = false,
        .nwk_cfg.zczr_cfg = {
            .max_children = 10,
        },
    };
    esp_zb_init(&zb_cfg);

    /* Create the light endpoint */
    zigbee_create_endpoint();

    /* Register ZCL action callback */
    esp_zb_core_action_handler_register(zb_action_handler);

    /* Register raw ZCL command callback for custom handling of unregistered scenes */
    esp_zb_raw_command_handler_register(zb_raw_command_handler);

    /* BUG-444: show Identify, whichever way the coordinator asks for it */
    esp_zb_identify_notify_handler_register(ZIGBEE_ENDPOINT_ID, identify_notify_cb);

    /* Set Zigbee tx power */
    esp_zb_set_tx_power(13);  /* 13 dBm — max for ESP32-C6 802.15.4 */

#if CONFIG_SMARTLAMP_TEST_API
    {
        uint32_t test_mask = zb_test_channel_read_mask(
            ZB_TEST_CHANNEL_DEFAULT_PATH,
            (uint32_t)CONFIG_SMARTLAMP_ZB_TEST_CHANNEL_MASK);
        if (test_mask != ZB_TEST_ALL_CHANNELS_MASK) {
            ESP_ERROR_CHECK(esp_zb_set_primary_network_channel_set(test_mask));
            ESP_ERROR_CHECK(esp_zb_set_secondary_network_channel_set(test_mask));
            ESP_ERROR_CHECK(esp_zb_set_channel_mask(test_mask));
            ESP_LOGW(TAG, "TEST API: Zigbee steering channel mask locked to 0x%08lx",
                     (unsigned long)test_mask);
        }
    }
#endif

    ESP_LOGI(TAG, "Zigbee stack configured — starting main loop");
    ESP_ERROR_CHECK(esp_zb_start(false));

    /* Thread-safe periodic temperature reporting inside Zigbee event loop */
    esp_zb_scheduler_alarm(temp_report_cb, 0, 10000);

    /* From here on the button task may take the Zigbee lock (ZB-06). */
    s_zb_stack_ready = true;

    /* This blocks forever — Zigbee main loop */
    esp_zb_stack_main_loop();
}

/* =========================================================================
 * Main
 * ========================================================================= */

/**
 * Periodic callback to update the ZCL Temperature Measurement attribute.
 * Reads from the shared thermal_manager and publishes to ZCL every 10 seconds.
 * Driven entirely inside the Zigbee event loop to guarantee thread safety and
 * prevent stack overflows.
 */
static void temp_report_cb(uint8_t param)
{
    float temp_c = thermal_manager_get_temp();
    /* ZB-16: a faulted thermistor reads 0.0 °C here; publish ZCL's "invalid
     * measurement" (0x8000) instead of a plausible 0.00 °C. */
    int16_t zcl_temp = zb_temp_measured_value(temp_c, thermal_manager_is_faulted());
    ESP_LOGD(TAG, "ZCL Temp update: %.1f°C (raw=%d)", temp_c, zcl_temp);

    esp_zb_zcl_set_attribute_val(
        ZIGBEE_ENDPOINT_ID,
        ESP_ZB_ZCL_CLUSTER_ID_TEMP_MEASUREMENT,
        ESP_ZB_ZCL_CLUSTER_SERVER_ROLE,
        ESP_ZB_ZCL_ATTR_TEMP_MEASUREMENT_VALUE_ID,
        &zcl_temp,
        false);

    /* ZB-06: a button toggle whose report could not reach this task. */
    if (s_onoff_report_pending) {
        s_onoff_report_pending = false;
        button_report_onoff_cb(0);
    }

    /* Schedule next temperature report in 10 seconds */
    esp_zb_scheduler_alarm(temp_report_cb, 0, 10000);
}

void app_main(void)
{
    /* Force LED ring data pin LOW immediately to prevent floating-pin glow */
    gpio_reset_pin(LED_GPIO_PIN);
    gpio_set_direction(LED_GPIO_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LED_GPIO_PIN, 0);



    /* ---- Phase 1: NVS ---- */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    /* ---- Event logging FIRST (BUG-236, SH-18 / ZB-18) ----
     * event_log_init() sets up the 2 KB RAM ring and starts the serial listener
     * that handles TEST:*. It needs no NVS and does NOT mount LittleFS, so it
     * can run before anything else — and it has to: event_log_write() drops
     * every entry made before it. It used to sit after preset_manager_init()
     * (BUG-236: the preset self-heal ZB-62 asserts was lost), then after the
     * migration and boot validation below, which lost their entries the same
     * way. custom-wifi and the setup portal initialise in this order too.
     *
     * BUG-193: the ring is no longer the whole story. File persistence is armed
     * by event_log_attach_storage() after the mount below, and the entries
     * collected here are flushed into the file at that point. Serial remains the
     * only retrieval path (no HTTP server): DUMP_LOG reads back the CURRENT boot
     * from the ring, DUMP_LOG_ALL the persisted history across reboots and
     * firmware switches. The listener reads no NVS in a production build, so
     * starting it before the migration does not break "migrate before
     * anything reads NVS". */
    event_log_init();

    /* NVS schema migration (BUG-141, ota-architecture §7): run before
     * anything else reads NVS. A crash here is a crashing new image —
     * Tier 1 rolls back, and the additive rule (D10.2) means the old
     * firmware runs fine against whatever partial state was left. */
    ESP_ERROR_CHECK(lamp_nvs_migrate());

    /* Why did we just reboot? (BUG-248) Recorded BEFORE boot validation,
     * which can itself reset the device on its third un-validated boot
     * (custom-wifi's order). The ROM's own rst: banner is emitted while the
     * USB-JTAG CDC is still re-enumerating and is essentially never captured
     * by the host, so the app reports the reason once the port is back and a
     * monitor can see it. */
    lamp_reset_reason_report();

    /* ---- Boot validation (BUG-140, ota-architecture §5) ----
     * 3-strike counter first (before the Zigbee stack/effects — counts only
     * when the running image is PENDING_VERIFY; on the third un-validated
     * boot it erases otadata and restarts into the setup portal, NVS
     * preserved), then start the 30 s crash-free validation task (Tier 1). */
    lamp_boot_validate_early();
    lamp_boot_validate_start();

    /* ---- Boot counter (BUG-27: the shared implementation, same key) ---- */
    uint32_t boot_count = lamp_boot_count_increment();
    /* BUG-28: the low-heap watchdog (replaces the inline check that used to
     * live in temp_report_cb). */
    lamp_heap_monitor_start();

    /* ---- Read enclosure profile from NVS (written by setup portal) ---- */
    bool high_temp_profile = false;
    {
        nvs_handle_t dev_cfg;
        if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &dev_cfg) == ESP_OK) {
            char enclosure[32] = {0};
            size_t len = sizeof(enclosure);
            if (nvs_get_str(dev_cfg, NVS_KEY_ENCLOSURE, enclosure, &len) == ESP_OK) {
                high_temp_profile = (strcmp(enclosure, "high-temp") == 0);
            }
            nvs_close(dev_cfg);
        }
    }

    /* ---- Boot banner ---- */
    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "  Alurix Smart Lamp Kit — Zigbee 3.0 Router");
    ESP_LOGI(TAG, "  Firmware version : %s", FIRMWARE_VERSION);
    ESP_LOGI(TAG, "  LEDs: %d × SK6812 RGBW", NUM_LEDS);
    ESP_LOGI(TAG, "  Endpoint: %d (HA Color Dimmable Light)", ZIGBEE_ENDPOINT_ID);
    ESP_LOGI(TAG, "  Enclosure: %s (target %d°C)",
             high_temp_profile ? "High Temp" : "PLA",
             high_temp_profile ? 70 : 60);
    ESP_LOGI(TAG, "  Boot Count: %lu", boot_count);
    ESP_LOGI(TAG, "========================================");

    /* ---- Phase 2: LED strip + effects engine init ---- */
    led_strip_init();

    /* Power-on behavior (REQ §9.1 / ZCL StartUpOnOff, §9.2): read it BEFORE
     * the engine exists so the very first frame is already the right one.
     * The value under NVS_KEY_BOOT_POWER is the canonical lamp_boot_power_t
     * (0 restore, 1 off, 2 on, 3 toggle — BUG-246, NVS schema v3), which the
     * attribute handler writes after decoding the ZCL StartUpOnOff byte.
     * lamp_nvs_migrate() has already converted a pre-v3 raw ZCL byte by now.
     * NVS is authoritative; the ZBOSS RAM copy is synced from it, in ZCL
     * spelling, in the DEVICE_REBOOT signal handler.
     * BUG-245: this used to be applied only after the Zigbee stack came up
     * (DEVICE_REBOOT signal), so with "Always Off" the lamp restored ON,
     * rendered for the whole stack start-up, then went dark. */
    uint8_t stored_policy = (uint8_t)LAMP_BOOT_POWER_RESTORE;
    {
        nvs_handle_t dev_cfg;
        if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &dev_cfg) == ESP_OK) {
            nvs_get_u8(dev_cfg, NVS_KEY_BOOT_POWER, &stored_policy);
            nvs_close(dev_cfg);
        }
    }
    s_boot_power = lamp_boot_power_from_canonical(stored_policy);

    effects_engine_config_t fx_config = {
        .led_strip  = s_led_strip,
        .num_leds   = NUM_LEDS,
        .boot_power = s_boot_power,
    };
    ESP_ERROR_CHECK(effects_engine_init(&fx_config));
    
    /* Initialize presets (which mounts LittleFS) and thermal manager */
    ESP_ERROR_CHECK(preset_manager_init());

    /* BUG-193: littlefs is mounted now — arm file persistence (REQ §13.3), which
     * also flushes everything the RAM ring collected above (including BUG-236's
     * preset self-heal) into the file. Never fatal: a failure leaves the RAM
     * ring serving DUMP_LOG as before. */
    event_log_attach_storage();
#if CONFIG_SMARTLAMP_TEST_API
    event_log_set_test_cmd_sink(zb_test_cmd_sink);
#endif

    /* FIRMWARE_VERSION already carries its "v" (BUG-342). */
    event_log_write("boot", "Zigbee Boot #%lu (%s) enclosure=%s",
                    (unsigned long)boot_count, FIRMWARE_VERSION,
                    high_temp_profile ? "high-temp" : "pla");

    if (thermal_manager_init(high_temp_profile) != ESP_OK) {
        ESP_LOGW(TAG, "Thermal manager failed to start");
    }

    /* Start the effects engine render task */
    ESP_ERROR_CHECK(effects_engine_start());

    /* ---- Phase 2b: Mirror the engine's boot state into the ZCL shadow ---- */
    {
        effects_state_t state;
        effects_engine_get_state(&state);

        /* The engine has already applied StartUpOnOff to the NVS-restored
         * state (see fx_config.boot_power above), so state.on IS the
         * power-on decision — the signal handler only syncs ZCL attributes. */
        s_light_on = state.on;
        s_light_level = zb_level_from_brightness(state.brightness);

        /* Initialize last-known-good level from NVS-restored state */
        if (s_light_level >= MIN_RESTORE_LEVEL) {
            s_last_nonzero_level = s_light_level;
        }
        /* else: keep default of 254 (full brightness) as fallback */

        /* No light_apply_state() here: the engine already holds this state,
         * and re-applying it turned brightness 1 into 0 (ZB-10). */
    }

    /* ---- Phase 3: Status LED + Button (ZB-08: shared status_led driver) ---- */
    ESP_ERROR_CHECK(status_led_init());
    ESP_ERROR_CHECK(button_handler_start_with_hooks(&BUTTON_HOOKS));

    /* ---- Phase 4: Temperature reporting (handled thread-safely in zigbee_task) ---- */

    /* ---- Phase 5: Zigbee stack (must run on dedicated task) ---- */
    xTaskCreate(zigbee_task, "zigbee_main", 8192, NULL, 5, NULL);

    ESP_LOGI(TAG, "Zigbee firmware initialized — waiting for network join");

    /* app_main returns — FreeRTOS scheduler keeps tasks running */
}
