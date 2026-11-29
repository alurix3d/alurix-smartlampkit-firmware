// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee ZCL attribute value conversions
 * (see zb_zcl_values.h).
 */

#include "zb_zcl_values.h"

#include <math.h>
#include <stddef.h>

uint8_t zb_level_from_brightness(uint8_t brightness)
{
    if (brightness == 0) {
        return 0;
    }
    return (brightness > 1) ? (uint8_t)(brightness - 1) : 1;
}

bool zb_level_cmd_fades_to_zero(uint8_t cmd_id, const uint8_t *payload,
                                uint16_t len)
{
    if (cmd_id != ZB_LEVEL_CMD_MOVE_TO_LEVEL &&
        cmd_id != ZB_LEVEL_CMD_MOVE_TO_LEVEL_WITH_ON_OFF) {
        return false;
    }
    return payload != NULL && len >= 1 && payload[0] == 0;
}

bool zb_level_is_restorable(uint8_t level, bool fading_to_zero)
{
    return level >= 1 && !fading_to_zero;
}

int16_t zb_temp_measured_value(float temp_c, bool faulted)
{
    if (faulted || isnan(temp_c)) {
        return ZB_TEMP_MEASURED_VALUE_UNKNOWN;
    }
    return (int16_t)(temp_c * 100.0f);
}

bool zb_is_lighting_command(uint16_t cluster_id, bool is_common,
                            bool to_our_endpoint)
{
    if (is_common || !to_our_endpoint) {
        return false;
    }
    return cluster_id == ZB_CLUSTER_ON_OFF ||
           cluster_id == ZB_CLUSTER_LEVEL_CONTROL ||
           cluster_id == ZB_CLUSTER_COLOR_CONTROL;
}

zb_scene_attr_action_t zb_scene_window_attr_action(bool sync_pending,
                                                   bool cmd_since_recall)
{
    if (!sync_pending) {
        return ZB_SCENE_ATTR_APPLY;
    }
    return cmd_since_recall ? ZB_SCENE_ATTR_CANCEL_SYNC : ZB_SCENE_ATTR_DROP;
}

uint8_t zb_scene_cancel_resync(bool cmd_onoff, bool cmd_level, bool cmd_color)
{
    uint8_t resync = 0;
    if (!cmd_onoff && !cmd_level) {
        resync |= ZB_SCENE_RESYNC_ONOFF_LEVEL;
    }
    if (!cmd_color) {
        resync |= ZB_SCENE_RESYNC_COLOR;
    }
    return resync;
}

uint8_t zb_lighting_cmd_bit(uint16_t cluster_id)
{
    switch (cluster_id) {
    case ZB_CLUSTER_ON_OFF:        return ZB_CMD_BIT_ONOFF;
    case ZB_CLUSTER_LEVEL_CONTROL: return ZB_CMD_BIT_LEVEL;
    case ZB_CLUSTER_COLOR_CONTROL: return ZB_CMD_BIT_COLOR;
    default:                       return 0;
    }
}

uint8_t zb_scene_cancel_resync_cmds(uint8_t cmd_bits)
{
    return zb_scene_cancel_resync((cmd_bits & ZB_CMD_BIT_ONOFF) != 0,
                                  (cmd_bits & ZB_CMD_BIT_LEVEL) != 0,
                                  (cmd_bits & ZB_CMD_BIT_COLOR) != 0);
}
