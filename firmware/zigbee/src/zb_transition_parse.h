// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee ZCL Transition Time & Scene Command Parser
 *
 * Pure, host-testable parser for ZCL command payload transition times
 * (Level Control and Color Control clusters) and Scenes cluster
 * modification command filtering (ZB-03, ZB-04, ZB-14, ZB-23).
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Maximum transition duration accepted from ZCL payloads (300,000 ms = 5 min). */
#define ZB_TRANSITION_MAX_MS                        300000U

/** ZCL sentinel meaning "use default / transition as fast as possible". */
#define ZB_TRANSITION_TIME_DEFAULT                  0xFFFFU

/* ZCL Cluster IDs */
#define ZB_PARSE_CLUSTER_SCENES                     0x0005U
#define ZB_PARSE_CLUSTER_LEVEL_CONTROL              0x0008U
#define ZB_PARSE_CLUSTER_COLOR_CONTROL              0x0300U

/* ZCL Scenes Cluster (0x0005) Command IDs */
#define ZB_PARSE_CMD_SCENES_ADD_SCENE               0x00U
#define ZB_PARSE_CMD_SCENES_VIEW_SCENE              0x01U
#define ZB_PARSE_CMD_SCENES_REMOVE_SCENE            0x02U
#define ZB_PARSE_CMD_SCENES_REMOVE_ALL_SCENES       0x03U
#define ZB_PARSE_CMD_SCENES_STORE_SCENE             0x04U
#define ZB_PARSE_CMD_SCENES_RECALL_SCENE            0x05U
#define ZB_PARSE_CMD_SCENES_GET_SCENE_MEMBERSHIP    0x06U
#define ZB_PARSE_CMD_SCENES_ENHANCED_ADD_SCENE      0x40U
#define ZB_PARSE_CMD_SCENES_ENHANCED_VIEW_SCENE     0x41U
#define ZB_PARSE_CMD_SCENES_COPY_SCENE              0x42U

/* ZCL Level Control Cluster (0x0008) Command IDs */
#define ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL             0x00U
#define ZB_PARSE_CMD_LEVEL_STEP                      0x02U
#define ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF 0x04U
#define ZB_PARSE_CMD_LEVEL_STEP_WITH_ON_OFF          0x06U

/* ZCL Color Control Cluster (0x0300) Command IDs */
#define ZB_PARSE_CMD_COLOR_MOVE_TO_HUE                        0x00U
#define ZB_PARSE_CMD_COLOR_MOVE_TO_SATURATION                 0x03U
#define ZB_PARSE_CMD_COLOR_MOVE_TO_HUE_AND_SATURATION         0x06U
#define ZB_PARSE_CMD_COLOR_MOVE_TO_COLOR                      0x07U
#define ZB_PARSE_CMD_COLOR_MOVE_TO_COLOR_TEMPERATURE          0x0AU
#define ZB_PARSE_CMD_COLOR_ENHANCED_MOVE_TO_HUE               0x40U
#define ZB_PARSE_CMD_COLOR_ENHANCED_MOVE_TO_HUE_AND_SATURATION 0x42U
#define ZB_PARSE_CMD_COLOR_STEP_COLOR_TEMP                    0x4CU

/**
 * Parse a ZCL cluster-specific command payload and return its transition
 * duration in milliseconds.
 *
 * Widens the 16-bit ZCL transition time (in deciseconds / tenths of a second)
 * to uint32_t before multiplying by 100 so values > 655 ds (65.5 s) never
 * overflow uint16_t (ZB-03), then clamps the result to ZB_TRANSITION_MAX_MS.
 *
 * If the command carries ZB_TRANSITION_TIME_DEFAULT (0xFFFF), @p default_deciseconds
 * is used instead (unless @p default_deciseconds is itself 0xFFFF, which yields 0).
 * If @p payload is NULL, shorter than the command's transition_time field offset,
 * or the cluster/command has no transition_time field, returns 0.
 *
 * @param cluster_id           ZCL cluster ID (0x0008, 0x0300).
 * @param cmd_id               Cluster-specific ZCL command ID.
 * @param payload              Pointer to ZCL command payload bytes.
 * @param payload_len          Length of @p payload in bytes.
 * @param default_deciseconds  Fallback transition time (in 0.1 s) when payload
 *                             carries 0xFFFF.
 * @return                     Transition time in milliseconds [0 .. ZB_TRANSITION_MAX_MS].
 */
uint32_t zb_parse_transition_time_ms(uint16_t cluster_id,
                                     uint8_t cmd_id,
                                     const uint8_t *payload,
                                     uint16_t payload_len,
                                     uint16_t default_deciseconds);

/**
 * Return true if a ZCL command is a Scenes cluster modification command
 * (AddScene, RemoveScene, RemoveAllScenes, StoreScene, EnhancedAddScene,
 * CopyScene) that must be rejected with UNSUP_CLUST_CMD / NOT_SUPPORTED
 * per REQ §3.4 (ZB-14).
 */
bool zb_is_unsupported_scenes_mod_cmd(uint16_t cluster_id,
                                      uint8_t cmd_id,
                                      bool is_common_command);

#ifdef __cplusplus
}
#endif
