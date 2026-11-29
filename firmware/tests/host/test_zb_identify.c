// SPDX-License-Identifier: GPL-3.0-only
/**
 * test_zb_identify.c — the Zigbee Identify overlay (BUG-444, REQ §5.3).
 *
 * Identify was advertised and did nothing visible. The overlay's job: show an
 * effect for the requested time, end on its own, and give way when asked. Clock
 * values near UINT32_MAX cover the 49-day wrap of a millisecond counter.
 */

#include "unity.h"
#include "zb_identify.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

#define N 11

static rgbw_color_t px[N];

static void fill_sentinel(void)
{
    memset(px, 0xAB, sizeof(px));
}

/* ---- start, expiry ---- */

void test_nothing_running_leaves_the_frame_alone(void)
{
    zb_identify_t z = {0};
    fill_sentinel();
    TEST_ASSERT_FALSE(zb_identify_render(&z, 1000, px, N));
    TEST_ASSERT_EQUAL_HEX8(0xAB, px[0].r);
}

void test_identify_shows_white_at_once(void)
{
    zb_identify_t z = {0};
    TEST_ASSERT_TRUE(zb_identify_start(&z, ZB_IDENTIFY_TIMED, 1000, 5000));
    TEST_ASSERT_TRUE(zb_identify_render(&z, 1000, px, N));
    for (int i = 0; i < N; i++) {
        TEST_ASSERT_EQUAL_UINT8(255, px[i].w);
        TEST_ASSERT_EQUAL_UINT8(0, px[i].r);
    }
}

void test_identify_breathes(void)
{
    zb_identify_t z = {0};
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 0, 10000);
    zb_identify_render(&z, 1000, px, N);    /* half a 2 s period: the trough */
    TEST_ASSERT_EQUAL_UINT8(0, px[0].w);
    zb_identify_render(&z, 500, px, N);
    TEST_ASSERT_UINT8_WITHIN(2, 128, px[0].w);
    zb_identify_render(&z, 1500, px, N);
    TEST_ASSERT_UINT8_WITHIN(2, 128, px[0].w);
    zb_identify_render(&z, 2000, px, N);
    TEST_ASSERT_EQUAL_UINT8(255, px[0].w);
}

void test_expires_at_its_end_and_not_before(void)
{
    zb_identify_t z = {0};
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 1000, 5000);
    TEST_ASSERT_FALSE(zb_identify_expire(&z, 5999));
    TEST_ASSERT_TRUE(zb_identify_render(&z, 5999, px, N));
    TEST_ASSERT_TRUE(zb_identify_expire(&z, 6000));
    TEST_ASSERT_EQUAL(ZB_IDENTIFY_NONE, z.kind);
    TEST_ASSERT_FALSE(zb_identify_expire(&z, 6001));
    TEST_ASSERT_FALSE(zb_identify_render(&z, 6001, px, N));
}

void test_render_past_the_end_draws_nothing_even_before_expire(void)
{
    zb_identify_t z = {0};
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 1000, 5000);
    fill_sentinel();
    TEST_ASSERT_FALSE(zb_identify_render(&z, 6000, px, N));
    TEST_ASSERT_EQUAL_HEX8(0xAB, px[0].w);
}

void test_expiry_survives_the_clock_wrap(void)
{
    zb_identify_t z = {0};
    uint32_t t0 = UINT32_MAX - 1000;
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, t0, 5000);
    TEST_ASSERT_FALSE(zb_identify_expire(&z, t0 + 2000));   /* wrapped, not over */
    TEST_ASSERT_TRUE(zb_identify_render(&z, t0 + 2000, px, N));
    TEST_ASSERT_TRUE(zb_identify_expire(&z, t0 + 5000));
}

/* ---- repeats and replacement ---- */

void test_repeat_extends_without_restarting_the_animation(void)
{
    zb_identify_t z = {0};
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 0, 3000);
    TEST_ASSERT_FALSE(zb_identify_start(&z, ZB_IDENTIFY_TIMED, 1000, 5000));
    TEST_ASSERT_EQUAL_UINT32(0, z.start_ms);
    TEST_ASSERT_EQUAL_UINT32(6000, z.end_ms);
}

void test_a_different_kind_replaces_the_running_one(void)
{
    zb_identify_t z = {0};
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 0, 60000);
    TEST_ASSERT_TRUE(zb_identify_start(&z, ZB_IDENTIFY_OKAY, 1000, 1000));
    TEST_ASSERT_EQUAL(ZB_IDENTIFY_OKAY, z.kind);
    TEST_ASSERT_EQUAL_UINT32(2000, z.end_ms);
}

void test_stop_reports_whether_one_was_running(void)
{
    zb_identify_t z = {0};
    TEST_ASSERT_FALSE(zb_identify_stop(&z));
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 0, 5000);
    TEST_ASSERT_TRUE(zb_identify_stop(&z));
    TEST_ASSERT_FALSE(zb_identify_render(&z, 100, px, N));
}

/* ---- the stack's countdown belongs to the timed Identify alone ---- */

void test_countdown_ending_ends_a_timed_identify(void)
{
    zb_identify_t z = {0};
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 0, 5000);
    TEST_ASSERT_TRUE(zb_identify_timed_off(&z));
    TEST_ASSERT_EQUAL(ZB_IDENTIFY_NONE, z.kind);
}

void test_countdown_ending_leaves_a_trigger_effect_running(void)
{
    /* Identify 3 s, then Breathe at 1 s: the 3 s countdown must not end it. */
    zb_identify_t z = {0};
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 0, 3000);
    zb_identify_trigger(&z, 0x01, 1000);
    TEST_ASSERT_FALSE(zb_identify_timed_off(&z));
    TEST_ASSERT_EQUAL(ZB_IDENTIFY_BREATHE, z.kind);
}

void test_timed_may_show_unless_a_trigger_effect_is_running(void)
{
    zb_identify_t z = {0};
    TEST_ASSERT_TRUE(zb_identify_timed_may_show(&z));
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 0, 5000);
    TEST_ASSERT_TRUE(zb_identify_timed_may_show(&z));
    zb_identify_trigger(&z, 0x0b, 100);
    TEST_ASSERT_FALSE(zb_identify_timed_may_show(&z));
}

/* ---- Trigger Effect ---- */

void test_blink_is_on_then_off_once(void)
{
    zb_identify_t z = {0};
    TEST_ASSERT_TRUE(zb_identify_trigger(&z, 0x00, 0));
    zb_identify_render(&z, 100, px, N);
    TEST_ASSERT_EQUAL_UINT8(255, px[0].w);
    zb_identify_render(&z, 600, px, N);
    TEST_ASSERT_EQUAL_UINT8(0, px[0].w);
    TEST_ASSERT_TRUE(zb_identify_expire(&z, 1000));
}

void test_breathe_is_fifteen_one_second_breaths(void)
{
    zb_identify_t z = {0};
    TEST_ASSERT_TRUE(zb_identify_trigger(&z, 0x01, 0));
    TEST_ASSERT_EQUAL(ZB_IDENTIFY_BREATHE, z.kind);
    TEST_ASSERT_EQUAL_UINT32(15000, z.end_ms);
    zb_identify_render(&z, 500, px, N);
    TEST_ASSERT_EQUAL_UINT8(0, px[0].w);
}

void test_okay_is_green_for_a_second(void)
{
    zb_identify_t z = {0};
    TEST_ASSERT_TRUE(zb_identify_trigger(&z, 0x02, 0));
    TEST_ASSERT_EQUAL_UINT32(1000, z.end_ms);
    zb_identify_render(&z, 500, px, N);
    TEST_ASSERT_EQUAL_UINT8(255, px[0].g);
    TEST_ASSERT_EQUAL_UINT8(0, px[0].r);
}

void test_channel_change_is_orange_for_eight_seconds(void)
{
    zb_identify_t z = {0};
    TEST_ASSERT_TRUE(zb_identify_trigger(&z, 0x0b, 0));
    TEST_ASSERT_EQUAL_UINT32(8000, z.end_ms);
    zb_identify_render(&z, 500, px, N);
    TEST_ASSERT_EQUAL_UINT8(255, px[0].r);
    TEST_ASSERT_EQUAL_UINT8(165, px[0].g);
}

void test_stop_effect_ends_now(void)
{
    zb_identify_t z = {0};
    zb_identify_trigger(&z, 0x01, 0);
    TEST_ASSERT_TRUE(zb_identify_trigger(&z, ZB_IDENTIFY_EFFECT_STOP, 100));
    TEST_ASSERT_EQUAL(ZB_IDENTIFY_NONE, z.kind);
}

void test_finish_effect_completes_the_current_breath(void)
{
    zb_identify_t z = {0};
    zb_identify_trigger(&z, 0x01, 0);
    TEST_ASSERT_TRUE(zb_identify_trigger(&z, ZB_IDENTIFY_EFFECT_FINISH, 2300));
    TEST_ASSERT_EQUAL(ZB_IDENTIFY_BREATHE, z.kind);
    TEST_ASSERT_EQUAL_UINT32(3000, z.end_ms);
}

void test_finish_effect_exactly_on_a_cycle_boundary_ends_now(void)
{
    zb_identify_t z = {0};
    zb_identify_trigger(&z, 0x01, 0);
    zb_identify_trigger(&z, ZB_IDENTIFY_EFFECT_FINISH, 2000);
    TEST_ASSERT_EQUAL_UINT32(2000, z.end_ms);
    TEST_ASSERT_TRUE(zb_identify_expire(&z, 2000));
}

void test_finish_never_lengthens_an_effect(void)
{
    zb_identify_t z = {0};
    zb_identify_trigger(&z, 0x0b, 0);       /* orange, 8 s, no cycles */
    zb_identify_trigger(&z, ZB_IDENTIFY_EFFECT_FINISH, 1000);
    TEST_ASSERT_EQUAL_UINT32(8000, z.end_ms);
}

void test_finish_with_nothing_running_is_harmless(void)
{
    zb_identify_t z = {0};
    TEST_ASSERT_TRUE(zb_identify_trigger(&z, ZB_IDENTIFY_EFFECT_FINISH, 100));
    TEST_ASSERT_EQUAL(ZB_IDENTIFY_NONE, z.kind);
}

void test_unknown_effect_changes_nothing(void)
{
    zb_identify_t z = {0};
    zb_identify_start(&z, ZB_IDENTIFY_TIMED, 0, 5000);
    TEST_ASSERT_FALSE(zb_identify_trigger(&z, 0x7f, 100));
    TEST_ASSERT_EQUAL(ZB_IDENTIFY_TIMED, z.kind);
    TEST_ASSERT_EQUAL_UINT32(5000, z.end_ms);
}

/* ---- payloads ---- */

void test_parse_time_is_little_endian(void)
{
    const uint8_t p[] = { 0x2c, 0x01 };
    uint16_t s = 0;
    TEST_ASSERT_TRUE(zb_identify_parse_time(p, sizeof(p), &s));
    TEST_ASSERT_EQUAL_UINT16(300, s);
}

void test_parse_rejects_short_payloads(void)
{
    const uint8_t p[] = { 0x01 };
    uint16_t s = 7;
    uint8_t e = 7;
    TEST_ASSERT_FALSE(zb_identify_parse_time(p, 1, &s));
    TEST_ASSERT_EQUAL_UINT16(7, s);
    TEST_ASSERT_FALSE(zb_identify_parse_effect(p, 1, &e));
    TEST_ASSERT_EQUAL_UINT8(7, e);
}

void test_parse_effect_reads_the_identifier(void)
{
    const uint8_t p[] = { 0x0b, 0x00 };
    uint8_t e = 0;
    TEST_ASSERT_TRUE(zb_identify_parse_effect(p, sizeof(p), &e));
    TEST_ASSERT_EQUAL_UINT8(0x0b, e);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_nothing_running_leaves_the_frame_alone);
    RUN_TEST(test_identify_shows_white_at_once);
    RUN_TEST(test_identify_breathes);
    RUN_TEST(test_expires_at_its_end_and_not_before);
    RUN_TEST(test_render_past_the_end_draws_nothing_even_before_expire);
    RUN_TEST(test_expiry_survives_the_clock_wrap);
    RUN_TEST(test_repeat_extends_without_restarting_the_animation);
    RUN_TEST(test_a_different_kind_replaces_the_running_one);
    RUN_TEST(test_stop_reports_whether_one_was_running);
    RUN_TEST(test_countdown_ending_ends_a_timed_identify);
    RUN_TEST(test_countdown_ending_leaves_a_trigger_effect_running);
    RUN_TEST(test_timed_may_show_unless_a_trigger_effect_is_running);
    RUN_TEST(test_blink_is_on_then_off_once);
    RUN_TEST(test_breathe_is_fifteen_one_second_breaths);
    RUN_TEST(test_okay_is_green_for_a_second);
    RUN_TEST(test_channel_change_is_orange_for_eight_seconds);
    RUN_TEST(test_stop_effect_ends_now);
    RUN_TEST(test_finish_effect_completes_the_current_breath);
    RUN_TEST(test_finish_effect_exactly_on_a_cycle_boundary_ends_now);
    RUN_TEST(test_finish_never_lengthens_an_effect);
    RUN_TEST(test_finish_with_nothing_running_is_harmless);
    RUN_TEST(test_unknown_effect_changes_nothing);
    RUN_TEST(test_parse_time_is_little_endian);
    RUN_TEST(test_parse_rejects_short_payloads);
    RUN_TEST(test_parse_effect_reads_the_identifier);
    return UNITY_END();
}
