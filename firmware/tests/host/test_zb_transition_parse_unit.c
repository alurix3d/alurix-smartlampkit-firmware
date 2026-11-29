// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Zigbee ZCL Transition Parser & Color Conversion Unit Tests
 *
 * Host C unit tests covering:
 *   - ZB-03: uint32_t widening of ZCL transition_time > 655 ds (e.g. ds=1000 -> 100,000 ms,
 *            not uint16_t overflow 34,464 ms) and clamping at ZB_TRANSITION_MAX_MS (300,000 ms).
 *   - ZB-04: The transition_time byte offset of every Level and Color command the
 *            raw handler parses, truncated payloads, 0xFFFF default_deciseconds
 *            handling, and the commands that carry no transition (ColorLoopSet).
 *   - ZB-13: Extracted rgb_to_hs, rgb_to_xy, and Scene 3 / Scene 5 representative
 *            display colours.
 *   - ZB-14: ZCL Scenes modification command filter (Add, Remove, RemoveAll, Store,
 *            EnhancedAdd, Copy).
 */

#include "unity.h"
#include "zb_transition_parse.h"
#include "zb_color_conv.h"
#include <stddef.h>
#include <stdint.h>

void setUp(void) {}
void tearDown(void) {}

/* =========================================================================
 * ZB-04: Per-command payload offset tests
 * ========================================================================= */

void test_move_to_level_and_with_on_off_offset(void)
{
    /* Payload: level=0x80, transition_time=0x0019 (25 ds = 2500 ms) */
    const uint8_t payload[3] = { 0x80, 0x19, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(
        2500U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL,
                                    payload, sizeof(payload), 0));
    TEST_ASSERT_EQUAL_UINT32(
        2500U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL_WITH_ON_OFF,
                                    payload, sizeof(payload), 0));
}

void test_step_level_and_with_on_off_offset(void)
{
    /* Payload: step_mode=0x00, step_size=0x20, transition_time=0x000F (15 ds = 1500 ms) */
    const uint8_t payload[4] = { 0x00, 0x20, 0x0F, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(
        1500U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_STEP,
                                    payload, sizeof(payload), 0));
    TEST_ASSERT_EQUAL_UINT32(
        1500U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_STEP_WITH_ON_OFF,
                                    payload, sizeof(payload), 0));
}

void test_move_to_hue_offset(void)
{
    /* Payload: hue=0x40, direction=0x00, transition_time=0x0028 (40 ds = 4000 ms) */
    const uint8_t payload[4] = { 0x40, 0x00, 0x28, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(
        4000U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_COLOR_CONTROL,
                                    ZB_PARSE_CMD_COLOR_MOVE_TO_HUE,
                                    payload, sizeof(payload), 0));
}

void test_move_to_saturation_offset(void)
{
    /* Payload: sat=0xFE, transition_time=0x0014 (20 ds = 2000 ms) */
    const uint8_t payload[3] = { 0xFE, 0x14, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(
        2000U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_COLOR_CONTROL,
                                    ZB_PARSE_CMD_COLOR_MOVE_TO_SATURATION,
                                    payload, sizeof(payload), 0));
}

void test_move_to_hue_and_saturation_offset(void)
{
    /* Payload: hue=0x80, sat=0xFE, transition_time=0x001E (30 ds = 3000 ms) */
    const uint8_t payload[4] = { 0x80, 0xFE, 0x1E, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(
        3000U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_COLOR_CONTROL,
                                    ZB_PARSE_CMD_COLOR_MOVE_TO_HUE_AND_SATURATION,
                                    payload, sizeof(payload), 0));
}

void test_move_to_color_xy_offset(void)
{
    /* Payload: color_x=0x3000, color_y=0x4000, transition_time=0x0032 (50 ds = 5000 ms) */
    const uint8_t payload[6] = { 0x00, 0x30, 0x00, 0x40, 0x32, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(
        5000U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_COLOR_CONTROL,
                                    ZB_PARSE_CMD_COLOR_MOVE_TO_COLOR,
                                    payload, sizeof(payload), 0));
}

void test_move_to_color_temperature_offset(void)
{
    /* Payload: mireds=250 (0x00FA), transition_time=0x0023 (35 ds = 3500 ms) */
    const uint8_t payload[4] = { 0xFA, 0x00, 0x23, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(
        3500U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_COLOR_CONTROL,
                                    ZB_PARSE_CMD_COLOR_MOVE_TO_COLOR_TEMPERATURE,
                                    payload, sizeof(payload), 0));
}

void test_enhanced_move_to_hue_and_sat_and_step_ct_offsets(void)
{
    /* Payload: 3 header bytes + transition_time=0x0012 (18 ds = 1800 ms) */
    const uint8_t payload[5] = { 0x01, 0x02, 0x03, 0x12, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(
        1800U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_COLOR_CONTROL,
                                    ZB_PARSE_CMD_COLOR_ENHANCED_MOVE_TO_HUE,
                                    payload, sizeof(payload), 0));
    TEST_ASSERT_EQUAL_UINT32(
        1800U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_COLOR_CONTROL,
                                    ZB_PARSE_CMD_COLOR_ENHANCED_MOVE_TO_HUE_AND_SATURATION,
                                    payload, sizeof(payload), 0));
    TEST_ASSERT_EQUAL_UINT32(
        1800U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_COLOR_CONTROL,
                                    ZB_PARSE_CMD_COLOR_STEP_COLOR_TEMP,
                                    payload, sizeof(payload), 0));
}

void test_commands_without_a_transition_return_zero(void)
{
    /* ColorLoopSet (0x44): update flags, action, direction, then a 2-byte
     * loop time in whole SECONDS — not a transition (the pre-extraction
     * parser never read it). */
    const uint8_t loop_set[7] = { 0x0F, 0x01, 0x00, 0x19, 0x00, 0x00, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(0U, zb_parse_transition_time_ms(
        ZB_PARSE_CLUSTER_COLOR_CONTROL, 0x44, loop_set, sizeof(loop_set), 0));

    /* Recall Scene's optional transition is not applied (a recall activates
     * the preset as stored), so the parser does not read the Scenes cluster. */
    const uint8_t recall[5] = { 0x00, 0x00, 0x02, 0x14, 0x00 };
    TEST_ASSERT_EQUAL_UINT32(0U, zb_parse_transition_time_ms(
        ZB_PARSE_CLUSTER_SCENES, ZB_PARSE_CMD_SCENES_RECALL_SCENE,
        recall, sizeof(recall), 0));
}

void test_truncated_payloads_and_null_return_zero(void)
{
    const uint8_t buf[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    TEST_ASSERT_EQUAL_UINT32(0U, zb_parse_transition_time_ms(
        ZB_PARSE_CLUSTER_LEVEL_CONTROL, ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL, NULL, 3, 10));
    TEST_ASSERT_EQUAL_UINT32(0U, zb_parse_transition_time_ms(
        ZB_PARSE_CLUSTER_LEVEL_CONTROL, ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL, buf, 2, 10));
    TEST_ASSERT_EQUAL_UINT32(0U, zb_parse_transition_time_ms(
        ZB_PARSE_CLUSTER_LEVEL_CONTROL, ZB_PARSE_CMD_LEVEL_STEP, buf, 3, 10));
    TEST_ASSERT_EQUAL_UINT32(0U, zb_parse_transition_time_ms(
        ZB_PARSE_CLUSTER_COLOR_CONTROL, ZB_PARSE_CMD_COLOR_MOVE_TO_HUE, buf, 3, 10));
    TEST_ASSERT_EQUAL_UINT32(0U, zb_parse_transition_time_ms(
        ZB_PARSE_CLUSTER_COLOR_CONTROL, ZB_PARSE_CMD_COLOR_MOVE_TO_SATURATION, buf, 2, 10));
    TEST_ASSERT_EQUAL_UINT32(0U, zb_parse_transition_time_ms(
        ZB_PARSE_CLUSTER_COLOR_CONTROL, ZB_PARSE_CMD_COLOR_MOVE_TO_COLOR, buf, 5, 10));
    TEST_ASSERT_EQUAL_UINT32(0U, zb_parse_transition_time_ms(
        ZB_PARSE_CLUSTER_COLOR_CONTROL, ZB_PARSE_CMD_COLOR_ENHANCED_MOVE_TO_HUE, buf, 4, 10));
}

void test_ffff_uses_default_deciseconds(void)
{
    const uint8_t payload[3] = { 0xFE, 0xFF, 0xFF };
    TEST_ASSERT_EQUAL_UINT32(
        0U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL,
                                    payload, sizeof(payload), 0));
    TEST_ASSERT_EQUAL_UINT32(
        1500U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL,
                                    payload, sizeof(payload), 15));
    TEST_ASSERT_EQUAL_UINT32(
        0U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL,
                                    payload, sizeof(payload), 0xFFFF));
}

/* =========================================================================
 * ZB-03: uint16_t overflow regression (ds > 655 = 65.5 s)
 * ========================================================================= */

void test_zb03_transition_over_655_ds_does_not_overflow_uint16(void)
{
    /* ds = 656 (65.6 s = 65,600 ms): previously wrapped uint16_t to 64 ms! */
    const uint8_t p_656[3] = { 0xFE, (uint8_t)(656U & 0xFFU), (uint8_t)(656U >> 8) };
    TEST_ASSERT_EQUAL_UINT32(
        65600U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL,
                                    p_656, sizeof(p_656), 0));

    /* ds = 1000 (100.0 s = 100,000 ms): previously wrapped uint16_t to 34,464 ms! */
    const uint8_t p_1000[3] = { 0xFE, (uint8_t)(1000U & 0xFFU), (uint8_t)(1000U >> 8) };
    TEST_ASSERT_EQUAL_UINT32(
        100000U,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL,
                                    p_1000, sizeof(p_1000), 0));

    /* ds = 5000 (500.0 s = 500,000 ms): clamped to ZB_TRANSITION_MAX_MS (300,000 ms) */
    const uint8_t p_5000[3] = { 0xFE, (uint8_t)(5000U & 0xFFU), (uint8_t)(5000U >> 8) };
    TEST_ASSERT_EQUAL_UINT32(
        ZB_TRANSITION_MAX_MS,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL,
                                    p_5000, sizeof(p_5000), 0));

    /* ds = 0xFFFE (max non-default ZCL transition time): clamped to ZB_TRANSITION_MAX_MS */
    const uint8_t p_max[3] = { 0xFE, 0xFE, 0xFF };
    TEST_ASSERT_EQUAL_UINT32(
        ZB_TRANSITION_MAX_MS,
        zb_parse_transition_time_ms(ZB_PARSE_CLUSTER_LEVEL_CONTROL,
                                    ZB_PARSE_CMD_LEVEL_MOVE_TO_LEVEL,
                                    p_max, sizeof(p_max), 0));
}

/* =========================================================================
 * ZB-14: ZCL Scenes modification command filter
 * ========================================================================= */

void test_zb14_scenes_modification_commands_rejected(void)
{
    TEST_ASSERT_TRUE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x00, false)); /* AddScene */
    TEST_ASSERT_TRUE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x02, false)); /* RemoveScene */
    TEST_ASSERT_TRUE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x03, false)); /* RemoveAllScenes */
    TEST_ASSERT_TRUE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x04, false)); /* StoreScene */
    TEST_ASSERT_TRUE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x40, false)); /* EnhancedAddScene */
    TEST_ASSERT_TRUE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x42, false)); /* CopyScene */

    /* RecallScene (0x05), ViewScene (0x01), GetSceneMembership (0x06), and common commands must NOT be rejected */
    TEST_ASSERT_FALSE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x05, false));
    TEST_ASSERT_FALSE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x01, false));
    TEST_ASSERT_FALSE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x06, false));
    TEST_ASSERT_FALSE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_SCENES, 0x00, true));
    TEST_ASSERT_FALSE(zb_is_unsupported_scenes_mod_cmd(ZB_PARSE_CLUSTER_LEVEL_CONTROL, 0x00, false));
}

/* =========================================================================
 * ZB-13: Extracted ZCL color conversions and Scene 3 / Scene 5 colours
 * ========================================================================= */

void test_zb13_rgb_hs_and_xy_conversions(void)
{
    uint8_t h = 0, s = 0;
    rgb_to_hs(255, 0, 0, &h, &s);
    TEST_ASSERT_EQUAL_UINT8(0, h);
    TEST_ASSERT_EQUAL_UINT8(254, s);

    rgb_to_hs(0, 255, 0, &h, &s);
    TEST_ASSERT_INT_WITHIN(2, 85, (int)h);
    TEST_ASSERT_EQUAL_UINT8(254, s);

    rgb_to_hs(0, 0, 255, &h, &s);
    TEST_ASSERT_INT_WITHIN(2, 169, (int)h);
    TEST_ASSERT_EQUAL_UINT8(254, s);

    uint16_t x = 0, y = 0;
    rgb_to_xy(255, 0, 0, &x, &y);
    TEST_ASSERT_TRUE(x > 35000);
    TEST_ASSERT_TRUE(y > 18000);

    /* Black (0,0,0) falls back to D65 white point (0.3127, 0.3290) */
    rgb_to_xy(0, 0, 0, &x, &y);
    TEST_ASSERT_UINT16_WITHIN(10, (uint16_t)(0.3127f * 65536.0f), x);
    TEST_ASSERT_UINT16_WITHIN(10, (uint16_t)(0.3290f * 65536.0f), y);
}

void test_zb13_scene_3_and_5_representative_colors(void)
{
    rgbw_color_t zero = { 0, 0, 0, 0 };
    rgbw_color_t c_rainbow = zb_scene_representative_color(EFFECT_COLOR_CYCLE, zero);
    TEST_ASSERT_TRUE(c_rainbow.r > 0 || c_rainbow.g > 0 || c_rainbow.b > 0);
    TEST_ASSERT_EQUAL_UINT8(0, c_rainbow.w);

    rgbw_color_t c_candle = zb_scene_representative_color(EFFECT_CANDLE, zero);
    TEST_ASSERT_EQUAL_UINT8(255, c_candle.r);
    TEST_ASSERT_EQUAL_UINT8(80, c_candle.g);
    TEST_ASSERT_EQUAL_UINT8(0, c_candle.b);
    TEST_ASSERT_EQUAL_UINT8(0, c_candle.w);

    /* Explicit non-zero color1 is preserved unchanged */
    rgbw_color_t custom = { 10, 20, 30, 0 };
    rgbw_color_t c_custom = zb_scene_representative_color(EFFECT_CANDLE, custom);
    TEST_ASSERT_EQUAL_UINT8(10, c_custom.r);
    TEST_ASSERT_EQUAL_UINT8(20, c_custom.g);
    TEST_ASSERT_EQUAL_UINT8(30, c_custom.b);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_move_to_level_and_with_on_off_offset);
    RUN_TEST(test_step_level_and_with_on_off_offset);
    RUN_TEST(test_move_to_hue_offset);
    RUN_TEST(test_move_to_saturation_offset);
    RUN_TEST(test_move_to_hue_and_saturation_offset);
    RUN_TEST(test_move_to_color_xy_offset);
    RUN_TEST(test_move_to_color_temperature_offset);
    RUN_TEST(test_enhanced_move_to_hue_and_sat_and_step_ct_offsets);
    RUN_TEST(test_commands_without_a_transition_return_zero);
    RUN_TEST(test_truncated_payloads_and_null_return_zero);
    RUN_TEST(test_ffff_uses_default_deciseconds);
    RUN_TEST(test_zb03_transition_over_655_ds_does_not_overflow_uint16);
    RUN_TEST(test_zb14_scenes_modification_commands_rejected);
    RUN_TEST(test_zb13_rgb_hs_and_xy_conversions);
    RUN_TEST(test_zb13_scene_3_and_5_representative_colors);
    return UNITY_END();
}
