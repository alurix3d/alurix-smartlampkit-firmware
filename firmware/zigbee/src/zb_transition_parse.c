// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee ZCL Transition Time & Scene Command Parser
 *
 * Pure, host-testable implementation (ZB-03, ZB-04, ZB-14, ZB-23).
 */

#include "zb_transition_parse.h"
#include <stddef.h>

uint32_t zb_parse_transition_time_ms(uint16_t cluster_id,
                                     uint8_t cmd_id,
                                     const uint8_t *payload,
                                     uint16_t payload_len,
                                     uint16_t default_deciseconds)
{
    if (payload == NULL) {
        return 0;
    }

    uint16_t offset = 0;
    uint16_t min_len = 0;
    bool found = false;

    if (cluster_id == ZB_PARSE_CLUSTER_LEVEL_CONTROL) {
        if (cmd_id == ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL ||
            cmd_id == ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF) {
            /* Payload: level (1B) + transition_time (2B LE) */
            offset = 1;
            min_len = 3;
            found = true;
        } else if (cmd_id == ZB_PARSE_CMD_LEVEL_STEP ||
                   cmd_id == ZB_PARSE_CMD_LEVEL_STEP_WITH_ON_OFF) {
            /* Payload: step_mode (1B) + step_size (1B) + transition_time (2B LE) */
            offset = 2;
            min_len = 4;
            found = true;
        }
    } else if (cluster_id == ZB_PARSE_CLUSTER_COLOR_CONTROL) {
        if (cmd_id == ZB_PARSE_CMD_COLOR_MOVE_TO_HUE) {
            /* Payload: hue (1B) + direction (1B) + transition_time (2B LE) */
            offset = 2;
            min_len = 4;
            found = true;
        } else if (cmd_id == ZB_PARSE_CMD_COLOR_MOVE_TO_SATURATION) {
            /* Payload: saturation (1B) + transition_time (2B LE) */
            offset = 1;
            min_len = 3;
            found = true;
        } else if (cmd_id == ZB_PARSE_CMD_COLOR_MOVE_TO_HUE_AND_SATURATION) {
            /* Payload: hue (1B) + saturation (1B) + transition_time (2B LE) */
            offset = 2;
            min_len = 4;
            found = true;
        } else if (cmd_id == ZB_PARSE_CMD_COLOR_MOVE_TO_COLOR) {
            /* Payload: color_x (2B) + color_y (2B) + transition_time (2B LE) */
            offset = 4;
            min_len = 6;
            found = true;
        } else if (cmd_id == ZB_PARSE_CMD_COLOR_MOVE_TO_COLOR_TEMPERATURE) {
            /* Payload: mireds (2B) + transition_time (2B LE) */
            offset = 2;
            min_len = 4;
            found = true;
        } else if (cmd_id == ZB_PARSE_CMD_COLOR_ENHANCED_MOVE_TO_HUE ||
                   cmd_id == ZB_PARSE_CMD_COLOR_ENHANCED_MOVE_TO_HUE_AND_SATURATION ||
                   cmd_id == ZB_PARSE_CMD_COLOR_STEP_COLOR_TEMP) {
            /* Payload: 3B header + transition_time (2B LE). Not ColorLoopSet:
             * its time field is whole seconds per loop, not a transition. */
            offset = 3;
            min_len = 5;
            found = true;
        }
    }

    if (!found || payload_len < min_len) {
        return 0;
    }

    uint16_t raw_ds = (uint16_t)payload[offset] | ((uint16_t)payload[offset + 1] << 8);
    uint16_t ds = raw_ds;
    if (raw_ds == ZB_TRANSITION_TIME_DEFAULT) {
        if (default_deciseconds == ZB_TRANSITION_TIME_DEFAULT) {
            return 0;
        }
        ds = default_deciseconds;
    }

    /* ZB-03: Widen to uint32_t before multiplying by 100 so ds > 655 (65.5 s)
     * never overflows uint16_t, then clamp to ZB_TRANSITION_MAX_MS (300,000 ms). */
    uint32_t ms = (uint32_t)ds * 100U;
    if (ms > ZB_TRANSITION_MAX_MS) {
        ms = ZB_TRANSITION_MAX_MS;
    }
    return ms;
}

bool zb_is_unsupported_scenes_mod_cmd(uint16_t cluster_id,
                                      uint8_t cmd_id,
                                      bool is_common_command)
{
    if (is_common_command || cluster_id != ZB_PARSE_CLUSTER_SCENES) {
        return false;
    }
    switch (cmd_id) {
        case ZB_PARSE_CMD_SCENES_ADD_SCENE:
        case ZB_PARSE_CMD_SCENES_REMOVE_SCENE:
        case ZB_PARSE_CMD_SCENES_REMOVE_ALL_SCENES:
        case ZB_PARSE_CMD_SCENES_STORE_SCENE:
        case ZB_PARSE_CMD_SCENES_ENHANCED_ADD_SCENE:
        case ZB_PARSE_CMD_SCENES_COPY_SCENE:
            return true;
        default:
            return false;
    }
}
