// SPDX-License-Identifier: GPL-3.0-only
/**
 * test_zb_zcl_values.c — Zigbee ZCL attribute value conversions.
 *
 * ZB-10: a lamp dimmed to a nightlight level (ZCL 1..9) came back at 100%
 * after Off/On or a reboot. Brightness 1 mapped to level 0, levels below 10
 * were never remembered, and the fade steps of MoveToLevel(0) are what that
 * threshold existed to filter.
 *
 * ZB-16: a faulted thermistor reads 0.0 °C in the thermal manager, and the
 * lamp published that as a real Temperature Measurement value.
 *
 * ZB-12: inside a scene recall's sync window, ZBOSS fires attribute callbacks
 * carrying the scene table's stale values (#72: ZB-30, ZB-31, ZB-34). Only a
 * lighting command received after the recall may cancel the sync, and a
 * cancelled sync must still report what the command does not set.
 */

#include "unity.h"
#include "zb_zcl_values.h"

#include <math.h>
#include <stddef.h>

void setUp(void) {}
void tearDown(void) {}

/* The firmware's level → brightness rule, as used throughout main.c. */
static uint8_t brightness_from_level(uint8_t level)
{
    return (level >= 254) ? 255 : (uint8_t)(level + 1);
}

/* ---- Level ↔ brightness (ZB-10) ---- */

/** REQ §9.1: an off engine is ZCL level 0. */
void test_brightness_zero_is_level_zero(void)
{
    TEST_ASSERT_EQUAL_UINT8(0, zb_level_from_brightness(0));
}

/** REQ §9.1 (ZB-10): the dimmest lit brightness is a lit level, not 0.
 *  The old rule (brightness - 1) made it level 0, which boot then applied
 *  to the engine as brightness 0. */
void test_brightness_one_is_level_one(void)
{
    TEST_ASSERT_EQUAL_UINT8(1, zb_level_from_brightness(1));
}

void test_brightness_range_ends(void)
{
    TEST_ASSERT_EQUAL_UINT8(1, zb_level_from_brightness(2));
    TEST_ASSERT_EQUAL_UINT8(254, zb_level_from_brightness(255));
}

/** REQ §9.1: every ZCL level the coordinator can set survives the trip
 *  through the engine's brightness and back (what a reboot does). */
void test_every_level_round_trips_through_brightness(void)
{
    for (int level = 1; level <= 254; level++) {
        uint8_t back = zb_level_from_brightness(brightness_from_level((uint8_t)level));
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(level, back, "level did not round-trip");
    }
}

/** Every lit brightness stays lit as a level. */
void test_no_lit_brightness_maps_to_off(void)
{
    for (int b = 1; b <= 255; b++) {
        TEST_ASSERT_TRUE(zb_level_from_brightness((uint8_t)b) >= 1);
    }
}

/* ---- Fade-to-zero detection (ZB-10) ---- */

void test_move_to_level_zero_fades_to_zero(void)
{
    const uint8_t p[] = {0x00, 0x0A, 0x00};   /* level 0, 1.0 s */
    TEST_ASSERT_TRUE(zb_level_cmd_fades_to_zero(ZB_LEVEL_CMD_MOVE_TO_LEVEL, p, sizeof p));
    TEST_ASSERT_TRUE(zb_level_cmd_fades_to_zero(ZB_LEVEL_CMD_MOVE_TO_LEVEL_WITH_ON_OFF, p, sizeof p));
}

/** A level-only payload (no transition field) is still a fade target. */
void test_move_to_level_zero_without_transition_field(void)
{
    const uint8_t p[] = {0x00};
    TEST_ASSERT_TRUE(zb_level_cmd_fades_to_zero(ZB_LEVEL_CMD_MOVE_TO_LEVEL_WITH_ON_OFF, p, 1));
}

/** A nightlight level is a destination, not a fade to off. */
void test_move_to_low_level_does_not_fade_to_zero(void)
{
    const uint8_t p[] = {0x03, 0x0A, 0x00};
    TEST_ASSERT_FALSE(zb_level_cmd_fades_to_zero(ZB_LEVEL_CMD_MOVE_TO_LEVEL, p, sizeof p));
    TEST_ASSERT_FALSE(zb_level_cmd_fades_to_zero(ZB_LEVEL_CMD_MOVE_TO_LEVEL_WITH_ON_OFF, p, sizeof p));
}

/** Move (0x01), Step (0x02), Stop (0x03) and their OnOff variants clear the
 *  flag: a Stop mid-fade leaves a level the user chose. */
void test_other_level_commands_do_not_fade_to_zero(void)
{
    const uint8_t p[] = {0x00, 0x00, 0x00, 0x00};
    const uint8_t cmds[] = {0x01, 0x02, 0x03, 0x05, 0x06, 0x07};
    for (size_t i = 0; i < sizeof cmds; i++) {
        TEST_ASSERT_FALSE(zb_level_cmd_fades_to_zero(cmds[i], p, sizeof p));
    }
}

void test_empty_payload_does_not_fade_to_zero(void)
{
    TEST_ASSERT_FALSE(zb_level_cmd_fades_to_zero(ZB_LEVEL_CMD_MOVE_TO_LEVEL, NULL, 0));
    const uint8_t p[] = {0x00};
    TEST_ASSERT_FALSE(zb_level_cmd_fades_to_zero(ZB_LEVEL_CMD_MOVE_TO_LEVEL, p, 0));
}

/* ---- Which levels On restores (ZB-10) ---- */

/** REQ §9.1 (ZB-10): levels 1..9 used to be discarded (threshold 10). */
void test_nightlight_levels_are_restorable(void)
{
    for (int level = 1; level <= 9; level++) {
        TEST_ASSERT_TRUE(zb_level_is_restorable((uint8_t)level, false));
    }
    TEST_ASSERT_TRUE(zb_level_is_restorable(254, false));
}

void test_level_zero_is_not_restorable(void)
{
    TEST_ASSERT_FALSE(zb_level_is_restorable(0, false));
}

/** The steps of a fade to off never become the restore level. */
void test_fade_steps_are_not_restorable(void)
{
    TEST_ASSERT_FALSE(zb_level_is_restorable(200, true));
    TEST_ASSERT_FALSE(zb_level_is_restorable(1, true));
}

/* ---- Temperature Measurement (ZB-16) ---- */

void test_temperature_in_hundredths(void)
{
    TEST_ASSERT_EQUAL_INT16(2512, zb_temp_measured_value(25.125f, false));
    TEST_ASSERT_EQUAL_INT16(0, zb_temp_measured_value(0.0f, false));
    TEST_ASSERT_EQUAL_INT16(-550, zb_temp_measured_value(-5.5f, false));
}

/** REQ §4.2 (ZB-16): the thermal manager holds 0.0 °C while faulted; the
 *  lamp must publish "invalid measurement", not 0.00 °C. */
void test_faulted_thermistor_is_unknown(void)
{
    TEST_ASSERT_EQUAL_INT16(-32768, ZB_TEMP_MEASURED_VALUE_UNKNOWN);
    TEST_ASSERT_EQUAL_INT16(ZB_TEMP_MEASURED_VALUE_UNKNOWN, zb_temp_measured_value(0.0f, true));
    TEST_ASSERT_EQUAL_INT16(ZB_TEMP_MEASURED_VALUE_UNKNOWN, zb_temp_measured_value(42.0f, true));
}

void test_no_reading_is_unknown(void)
{
    TEST_ASSERT_EQUAL_INT16(ZB_TEMP_MEASURED_VALUE_UNKNOWN, zb_temp_measured_value(NAN, false));
}

/* ---- Scene recall window (ZB-12) ---- */

/** REQ §3.4: without a pending scene sync every callback is applied. */
void test_no_pending_sync_applies(void)
{
    TEST_ASSERT_EQUAL_INT(ZB_SCENE_ATTR_APPLY, zb_scene_window_attr_action(false, false));
    TEST_ASSERT_EQUAL_INT(ZB_SCENE_ATTR_APPLY, zb_scene_window_attr_action(false, true));
}

/** REQ §3.4 (#72): a callback with no command behind it during the window is
 *  the scene table's stale value or a pre-recall transition step — dropped,
 *  so Phase 1 re-applies the preset. */
void test_unflagged_callback_in_window_is_dropped(void)
{
    TEST_ASSERT_EQUAL_INT(ZB_SCENE_ATTR_DROP, zb_scene_window_attr_action(true, false));
}

/** REQ §3.4 (ZB-12): a command received after the recall wins over the sync. */
void test_flagged_callback_in_window_cancels_sync(void)
{
    TEST_ASSERT_EQUAL_INT(ZB_SCENE_ATTR_CANCEL_SYNC, zb_scene_window_attr_action(true, true));
}

/** Only cluster-specific On/Off, Level and Color commands to our endpoint
 *  count as a command; a Scenes recall is what opens the window. */
void test_lighting_command_predicate(void)
{
    TEST_ASSERT_TRUE(zb_is_lighting_command(ZB_CLUSTER_ON_OFF, false, true));
    TEST_ASSERT_TRUE(zb_is_lighting_command(ZB_CLUSTER_LEVEL_CONTROL, false, true));
    TEST_ASSERT_TRUE(zb_is_lighting_command(ZB_CLUSTER_COLOR_CONTROL, false, true));
    TEST_ASSERT_FALSE(zb_is_lighting_command(0x0005 /* Scenes */, false, true));
    TEST_ASSERT_FALSE(zb_is_lighting_command(0x0000 /* Basic */, false, true));
    /* Read/Write Attributes are general commands, not lighting commands. */
    TEST_ASSERT_FALSE(zb_is_lighting_command(ZB_CLUSTER_LEVEL_CONTROL, true, true));
    TEST_ASSERT_FALSE(zb_is_lighting_command(ZB_CLUSTER_ON_OFF, false, false));
}

/** REQ §3.4 (ZB-30): turn_on, then recall scene 1. The On set the flag, the
 *  recall clears it, so the SDK's stale-level callback is dropped. */
void test_command_before_recall_does_not_cancel_its_sync(void)
{
    bool cmd_since_recall = zb_is_lighting_command(ZB_CLUSTER_ON_OFF, false, true);
    TEST_ASSERT_TRUE(cmd_since_recall);
    cmd_since_recall = false;               /* zb_schedule_scene_sync */
    TEST_ASSERT_EQUAL_INT(ZB_SCENE_ATTR_DROP,
                          zb_scene_window_attr_action(true, cmd_since_recall));
}

/** REQ §3.4 (ZB-12): recall scene 6 (red), then change the brightness: the
 *  colour must still reach the coordinator. Level and On/Off are the
 *  command's own. */
void test_level_command_resyncs_scene_colour(void)
{
    uint8_t r = zb_scene_cancel_resync(false, true, false);
    TEST_ASSERT_BITS_HIGH(ZB_SCENE_RESYNC_COLOR, r);
    TEST_ASSERT_BITS_LOW(ZB_SCENE_RESYNC_ONOFF_LEVEL, r);
    /* MoveToLevel(0) also sets On/Off off. */
    r = zb_scene_cancel_resync(true, true, false);
    TEST_ASSERT_EQUAL_HEX8(ZB_SCENE_RESYNC_COLOR, r);
}

void test_onoff_command_resyncs_scene_colour(void)
{
    TEST_ASSERT_EQUAL_HEX8(ZB_SCENE_RESYNC_COLOR, zb_scene_cancel_resync(true, false, false));
}

/** A colour command leaves the scene's On/Off and Level to be reported. */
void test_colour_command_resyncs_scene_onoff_and_level(void)
{
    TEST_ASSERT_EQUAL_HEX8(ZB_SCENE_RESYNC_ONOFF_LEVEL, zb_scene_cancel_resync(false, false, true));
}

void test_command_setting_everything_resyncs_nothing(void)
{
    TEST_ASSERT_EQUAL_HEX8(0, zb_scene_cancel_resync(true, true, true));
}

void test_lighting_cmd_bit_per_cluster(void)
{
    TEST_ASSERT_EQUAL_HEX8(ZB_CMD_BIT_ONOFF, zb_lighting_cmd_bit(ZB_CLUSTER_ON_OFF));
    TEST_ASSERT_EQUAL_HEX8(ZB_CMD_BIT_LEVEL, zb_lighting_cmd_bit(ZB_CLUSTER_LEVEL_CONTROL));
    TEST_ASSERT_EQUAL_HEX8(ZB_CMD_BIT_COLOR, zb_lighting_cmd_bit(ZB_CLUSTER_COLOR_CONTROL));
    TEST_ASSERT_EQUAL_HEX8(0, zb_lighting_cmd_bit(0x0005));   /* Scenes */
}

/** REQ §3.4 (ZB-12, #390 review): a MoveToLevel sent before the recall is
 *  still stepping when a MoveToHue arrives inside the window. A stale Level
 *  step is the first callback to cancel the sync, so its flags (level only)
 *  would re-sync colour and leave the old level. The command recorded was
 *  colour, so the scene's On/Off and Level are re-synced instead. */
void test_resync_follows_the_command_not_the_cancelling_callback(void)
{
    uint8_t cmds = zb_lighting_cmd_bit(ZB_CLUSTER_COLOR_CONTROL);
    TEST_ASSERT_EQUAL_HEX8(ZB_SCENE_RESYNC_ONOFF_LEVEL, zb_scene_cancel_resync_cmds(cmds));
    TEST_ASSERT_NOT_EQUAL(zb_scene_cancel_resync(false, true, false),
                          zb_scene_cancel_resync_cmds(cmds));
}

/** Every command since the recall counts: On, then a colour, set everything. */
void test_resync_covers_all_commands_since_the_recall(void)
{
    uint8_t cmds = zb_lighting_cmd_bit(ZB_CLUSTER_ON_OFF) |
                   zb_lighting_cmd_bit(ZB_CLUSTER_COLOR_CONTROL);
    TEST_ASSERT_EQUAL_HEX8(0, zb_scene_cancel_resync_cmds(cmds));
    TEST_ASSERT_EQUAL_HEX8(ZB_SCENE_RESYNC_COLOR,
                           zb_scene_cancel_resync_cmds(ZB_CMD_BIT_LEVEL));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_brightness_zero_is_level_zero);
    RUN_TEST(test_brightness_one_is_level_one);
    RUN_TEST(test_brightness_range_ends);
    RUN_TEST(test_every_level_round_trips_through_brightness);
    RUN_TEST(test_no_lit_brightness_maps_to_off);
    RUN_TEST(test_move_to_level_zero_fades_to_zero);
    RUN_TEST(test_move_to_level_zero_without_transition_field);
    RUN_TEST(test_move_to_low_level_does_not_fade_to_zero);
    RUN_TEST(test_other_level_commands_do_not_fade_to_zero);
    RUN_TEST(test_empty_payload_does_not_fade_to_zero);
    RUN_TEST(test_nightlight_levels_are_restorable);
    RUN_TEST(test_level_zero_is_not_restorable);
    RUN_TEST(test_fade_steps_are_not_restorable);
    RUN_TEST(test_temperature_in_hundredths);
    RUN_TEST(test_faulted_thermistor_is_unknown);
    RUN_TEST(test_no_reading_is_unknown);
    RUN_TEST(test_no_pending_sync_applies);
    RUN_TEST(test_unflagged_callback_in_window_is_dropped);
    RUN_TEST(test_flagged_callback_in_window_cancels_sync);
    RUN_TEST(test_lighting_command_predicate);
    RUN_TEST(test_command_before_recall_does_not_cancel_its_sync);
    RUN_TEST(test_level_command_resyncs_scene_colour);
    RUN_TEST(test_onoff_command_resyncs_scene_colour);
    RUN_TEST(test_colour_command_resyncs_scene_onoff_and_level);
    RUN_TEST(test_command_setting_everything_resyncs_nothing);
    RUN_TEST(test_lighting_cmd_bit_per_cluster);
    RUN_TEST(test_resync_follows_the_command_not_the_cancelling_callback);
    RUN_TEST(test_resync_covers_all_commands_since_the_recall);
    return UNITY_END();
}
