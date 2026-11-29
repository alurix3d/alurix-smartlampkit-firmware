// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal 10-second hold tests (BUG-379)
 *
 * REQ §7 (Physical Button): a 10 s hold is a factory reset — and it has to
 * work while the setup portal is running, which is where a lamp with unusable
 * Wi-Fi credentials sits. Customer-reported: a v0.5.2 beta tester could only
 * recover such a lamp by erasing NVS with esptool.
 *
 * Compiles the REAL firmware/setup-portal/src/portal_button.c. The physical
 * press is not automatable on the bench; the wiring into main.c is checked by
 * test_factory_reset_partitions.py.
 */

#include "unity.h"
#include "portal_button.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

#define STEP_MS 50u

/* Feed `pressed` every STEP_MS from *now for `duration_ms`; count the fires. */
static int feed(portal_button_t *b, bool pressed, uint32_t *now, uint32_t duration_ms)
{
    int fires = 0;
    for (uint32_t t = 0; t < duration_ms; t += STEP_MS) {
        if (portal_button_update(b, pressed, *now)) {
            fires++;
        }
        *now += STEP_MS;
    }
    return fires;
}

static portal_button_t released_at_boot(uint32_t *now)
{
    portal_button_t b;
    memset(&b, 0, sizeof(b));
    feed(&b, false, now, 200);
    return b;
}

static void test_a_short_press_does_nothing(void)
{
    uint32_t now = 1000;
    portal_button_t b = released_at_boot(&now);
    TEST_ASSERT_EQUAL(0, feed(&b, true, &now, 9900));
    TEST_ASSERT_EQUAL(0, feed(&b, false, &now, 500));
}

static void test_a_ten_second_hold_fires_once(void)
{
    uint32_t now = 1000;
    portal_button_t b = released_at_boot(&now);
    /* Held well past the threshold: still exactly one reset. */
    TEST_ASSERT_EQUAL(1, feed(&b, true, &now, 15000));
}

static void test_it_fires_at_ten_seconds_not_before(void)
{
    uint32_t now = 0;
    portal_button_t b = released_at_boot(&now);
    uint32_t start = now;
    TEST_ASSERT_FALSE(portal_button_update(&b, true, start));
    TEST_ASSERT_FALSE(portal_button_update(&b, true, start + PORTAL_BUTTON_HOLD_MS - 1));
    TEST_ASSERT_TRUE(portal_button_update(&b, true, start + PORTAL_BUTTON_HOLD_MS));
}

static void test_a_real_release_restarts_the_count(void)
{
    uint32_t now = 1000;
    portal_button_t b = released_at_boot(&now);
    TEST_ASSERT_EQUAL(0, feed(&b, true, &now, 6000));
    TEST_ASSERT_EQUAL(0, feed(&b, false, &now, 200));
    /* 6 s + 6 s is not a 10 s hold. */
    TEST_ASSERT_EQUAL(0, feed(&b, true, &now, 6000));
    TEST_ASSERT_EQUAL(1, feed(&b, true, &now, 4100));
}

static void test_contact_bounce_does_not_restart_the_count(void)
{
    uint32_t now = 1000;
    portal_button_t b = released_at_boot(&now);
    TEST_ASSERT_EQUAL(0, feed(&b, true, &now, 5000));
    /* One released sample, shorter than PORTAL_BUTTON_RELEASE_MS. */
    TEST_ASSERT_FALSE(portal_button_update(&b, false, now));
    now += 10;
    TEST_ASSERT_EQUAL(1, feed(&b, true, &now, 5100));
}

static void test_a_second_hold_fires_again(void)
{
    uint32_t now = 1000;
    portal_button_t b = released_at_boot(&now);
    TEST_ASSERT_EQUAL(1, feed(&b, true, &now, 10100));
    TEST_ASSERT_EQUAL(0, feed(&b, false, &now, 200));
    TEST_ASSERT_EQUAL(1, feed(&b, true, &now, 10100));
}

static void test_a_button_stuck_low_from_boot_never_fires(void)
{
    /* A shorted line must not put the recovery firmware in a reset loop. */
    uint32_t now = 0;
    portal_button_t b;
    memset(&b, 0, sizeof(b));
    TEST_ASSERT_EQUAL(0, feed(&b, true, &now, 60000));
}

static void test_the_hold_survives_a_millisecond_counter_wrap(void)
{
    uint32_t now = UINT32_MAX - 4000u;
    portal_button_t b = released_at_boot(&now);
    TEST_ASSERT_EQUAL(1, feed(&b, true, &now, 10100));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_short_press_does_nothing);
    RUN_TEST(test_a_ten_second_hold_fires_once);
    RUN_TEST(test_it_fires_at_ten_seconds_not_before);
    RUN_TEST(test_a_real_release_restarts_the_count);
    RUN_TEST(test_contact_bounce_does_not_restart_the_count);
    RUN_TEST(test_a_second_hold_fires_again);
    RUN_TEST(test_a_button_stuck_low_from_boot_never_fires);
    RUN_TEST(test_the_hold_survives_a_millisecond_counter_wrap);
    return UNITY_END();
}
