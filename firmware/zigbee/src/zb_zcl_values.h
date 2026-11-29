// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee ZCL attribute value conversions
 *
 * The pure arithmetic between the effects engine's state and the values the
 * lamp publishes on its ZCL clusters. No SDK types, no I/O — host-tested in
 * firmware/tests/host/test_zb_zcl_values.c.
 *
 *   - Level Control: engine brightness (0..255) ↔ ZCL CurrentLevel (0..254),
 *     and which Level commands are a fade to zero (ZB-10).
 *   - Temperature Measurement: °C → MeasuredValue, with the ZCL
 *     "invalid measurement" value for a faulted thermistor (ZB-16).
 *   - Scene recall window: what an attribute callback means while a
 *     deferred scene sync is pending, and what a cancelled sync must still
 *     tell the coordinator (ZB-12).
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** ZCL Level Control command IDs (ZCL §3.10.2.4); equal to the SDK's
 *  ESP_ZB_ZCL_CMD_LEVEL_CONTROL_* values, which this file cannot include. */
#define ZB_LEVEL_CMD_MOVE_TO_LEVEL              0x00
#define ZB_LEVEL_CMD_MOVE_TO_LEVEL_WITH_ON_OFF  0x04

/** ZCL Temperature Measurement MeasuredValue meaning "invalid measurement"
 *  (ZCL §4.4.2.2.1.1): 0x8000. */
#define ZB_TEMP_MEASURED_VALUE_UNKNOWN  ((int16_t)-32768)

/**
 * Engine brightness → ZCL CurrentLevel.
 *
 * The inverse of the firmware's level → brightness rule
 * (level >= 254 ? 255 : level + 1). Brightness 0 is level 0 (off); every
 * lit brightness is a level of at least 1. Brightness 1 used to map to
 * level 0, which the boot path then wrote back to the engine as "off".
 */
uint8_t zb_level_from_brightness(uint8_t brightness);

/**
 * Whether a Level Control command fades the lamp to zero.
 *
 * True only for MoveToLevel / MoveToLevelWithOnOff with a target level of 0.
 * While such a fade runs, the SDK reports every intermediate level
 * (254→…→2→1→0); none of them is a level the user chose, so none may become
 * the level an On command restores.
 *
 * @param cmd_id   Cluster-specific Level Control command ID
 * @param payload  ZCL payload (may be NULL when len is 0)
 * @param len      Payload length in bytes
 */
bool zb_level_cmd_fades_to_zero(uint8_t cmd_id, const uint8_t *payload,
                                uint16_t len);

/**
 * Whether a reported CurrentLevel may become the level On restores.
 *
 * Any lit level counts, including 1..9 (a nightlight), unless it is an
 * intermediate step of a fade to zero.
 */
bool zb_level_is_restorable(uint8_t level, bool fading_to_zero);

/**
 * °C → ZCL Temperature Measurement MeasuredValue (0.01 °C units).
 *
 * A faulted thermistor, or no reading at all, is
 * ZB_TEMP_MEASURED_VALUE_UNKNOWN — the thermal manager reports 0.0 °C while
 * faulted, which a coordinator would otherwise show as a real reading.
 */
int16_t zb_temp_measured_value(float temp_c, bool faulted);

/** ZCL cluster IDs (ZCL §3.8, §3.10, §5.2); equal to the SDK's
 *  ESP_ZB_ZCL_CLUSTER_ID_* values. */
#define ZB_CLUSTER_ON_OFF         0x0006
#define ZB_CLUSTER_LEVEL_CONTROL  0x0008
#define ZB_CLUSTER_COLOR_CONTROL  0x0300

/**
 * Whether a received ZCL frame is a lighting command for this lamp: a
 * cluster-specific On/Off, Level Control or Color Control command addressed
 * to our endpoint.
 *
 * A general (profile-wide) command such as Read or Write Attributes is not
 * one, and neither is a Scenes command — a recall is what opens the window
 * this answer is consulted in.
 */
bool zb_is_lighting_command(uint16_t cluster_id, bool is_common,
                            bool to_our_endpoint);

/** What zb_action_handler does with an On/Off, Level or Color attribute
 *  callback (zb_scene_window_attr_action). */
typedef enum {
    ZB_SCENE_ATTR_APPLY = 0,    /**< No scene sync pending: apply it. */
    ZB_SCENE_ATTR_DROP,         /**< Stale scene-table value: ignore it. */
    ZB_SCENE_ATTR_CANCEL_SYNC,  /**< A command arrived after the recall: it wins. */
} zb_scene_attr_action_t;

/**
 * Decide an attribute callback that arrives while a scene may be recalled.
 *
 * During a recall ZBOSS fires LevelControl / OnOff callbacks carrying the
 * scene table's stale values (#72: ZB-30, ZB-31, ZB-34), and the steps of a
 * transition started before the recall keep arriving too. Neither is a
 * command: they are dropped, and the deferred sync re-applies the preset.
 * Only a lighting command received after the recall was scheduled
 * (zb_is_lighting_command) cancels the sync, so the user is never ignored.
 *
 * @param sync_pending         a deferred scene sync is scheduled
 * @param cmd_since_recall     a lighting command arrived after it was
 */
zb_scene_attr_action_t zb_scene_window_attr_action(bool sync_pending,
                                                   bool cmd_since_recall);

/** Bits of zb_scene_cancel_resync(). */
#define ZB_SCENE_RESYNC_ONOFF_LEVEL  0x01
#define ZB_SCENE_RESYNC_COLOR        0x02

/**
 * Which of the recalled scene's attributes the coordinator must still be
 * told when a command cancels the deferred sync.
 *
 * Cancelling stops the sync's reports along with its re-apply, so anything
 * the command does not set would stay at its pre-scene value in Home
 * Assistant: recall scene 6 (red), change the brightness, and HA keeps the
 * previous colour. Colour is re-synced unless the command set it; On/Off and
 * Level only when the command touched neither (an On or a Level command has
 * its own restore and transition handling, which a scene write would race).
 */
uint8_t zb_scene_cancel_resync(bool cmd_onoff, bool cmd_level, bool cmd_color);

/** Bits of zb_lighting_cmd_bit(): the clusters the lighting commands received
 *  since a recall addressed. */
#define ZB_CMD_BIT_ONOFF  0x01
#define ZB_CMD_BIT_LEVEL  0x02
#define ZB_CMD_BIT_COLOR  0x04

/** The ZB_CMD_BIT_* of a lighting command's cluster; 0 for any other. */
uint8_t zb_lighting_cmd_bit(uint16_t cluster_id);

/**
 * zb_scene_cancel_resync() for the commands received since the recall
 * (@p cmd_bits, ZB_CMD_BIT_* recorded by the raw command handler).
 *
 * The attribute callback that cancels the sync is not necessarily the
 * command's: a Level step of a transition sent before the recall can arrive
 * after a MoveToHue sent inside the window, and is the first callback to
 * reach the window decision. Its flags would re-sync only colour and let
 * the old level stand; the recorded commands say colour was set, so the
 * scene's On/Off and Level are re-synced.
 */
uint8_t zb_scene_cancel_resync_cmds(uint8_t cmd_bits);

#ifdef __cplusplus
}
#endif
