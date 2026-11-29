// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal AP inactivity policy tests (BUG-320)
 *
 * REQ §14 (Captive Portal Timeout): the AP auto-disables after the configured
 * inactivity period on a provisioned device (BUG-22) — and BUG-320: an
 * unprovisioned device must never reach a state that needs a power cycle,
 * and an associated client counts as activity.
 *
 * Compiles the REAL firmware/setup-portal/src/ap_policy.c. The inputs are
 * gathered on-device by ap_timeout_task(); the two live cases (fresh device,
 * provisioned + associated bridge) are exercised by SP-070/SP-071 in the
 * portal debug HIL suite through the test API's "fire the timer" endpoint.
 */

#include "unity.h"
#include "ap_policy.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

#define TIMEOUT_MS (300u * 1000u)

static ap_timeout_ctx_t provisioned_idle(void)
{
    ap_timeout_ctx_t c;
    memset(&c, 0, sizeof(c));
    c.has_credentials = true;
    c.sta_connected = true;
    c.creds_proven = true;
    c.stations = 0;
    c.download_active = false;
    c.idle_ms = TIMEOUT_MS + 1;
    c.timeout_ms = TIMEOUT_MS;
    return c;
}

/* ---- BUG-22 still fires where it should ------------------------------ */

static void test_provisioned_idle_unassociated_tears_down(void)
{
    ap_timeout_ctx_t c = provisioned_idle();
    TEST_ASSERT_EQUAL(AP_TIMEOUT_TEARDOWN, ap_timeout_evaluate(&c));
}

static void test_recent_activity_keeps_the_ap(void)
{
    ap_timeout_ctx_t c = provisioned_idle();
    c.idle_ms = TIMEOUT_MS;             /* exactly at the limit: not yet */
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_ACTIVE, ap_timeout_evaluate(&c));
    c.idle_ms = 1000;
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_ACTIVE, ap_timeout_evaluate(&c));
}

/* ---- BUG-320 (1): an unprovisioned device is never stranded ---------- */

static void test_no_credentials_never_tears_down(void)
{
    ap_timeout_ctx_t c = provisioned_idle();
    c.has_credentials = false;
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_UNPROVISIONED, ap_timeout_evaluate(&c));
    c.idle_ms = 0xFFFFFFFFu;            /* idle forever: still kept */
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_UNPROVISIONED, ap_timeout_evaluate(&c));
}

/* ---- SP-01: unproven credentials with no station link keep the AP ---- */

static void test_unproven_credentials_without_sta_never_tear_down(void)
{
    /* A wrong password (conn_error=1), or credentials never tested:
     * credentials in NVS, they have not connected, STA down, phone gone.
     * Tearing the AP down here left no AP, no STA and a dark status LED
     * until a power cycle — BUG-320 reached another way. */
    ap_timeout_ctx_t c = provisioned_idle();
    c.sta_connected = false;
    c.creds_proven = false;
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_STA_DOWN, ap_timeout_evaluate(&c));
    TEST_ASSERT_FALSE(ap_timeout_verdict_resets_timer(AP_TIMEOUT_KEEP_STA_DOWN));
    TEST_ASSERT_EQUAL_STRING("keep-sta-down",
                             ap_timeout_verdict_name(AP_TIMEOUT_KEEP_STA_DOWN));

    /* If a phone is associated to the AP while STA is disconnected,
     * the station verdict still wins and resets the inactivity timer. */
    c.stations = 1;
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_STATION, ap_timeout_evaluate(&c));
    TEST_ASSERT_TRUE(ap_timeout_verdict_resets_timer(AP_TIMEOUT_KEEP_STATION));
}

static void test_validation_in_flight_keeps_the_ap(void)
{
    /* /api/provision stored new credentials and cleared the proof; the
     * validation task has dropped the STA and is still trying. */
    ap_timeout_ctx_t c = provisioned_idle();
    c.sta_connected = false;
    c.creds_proven = false;
    c.idle_ms = 0xFFFFFFFFu;
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_STA_DOWN, ap_timeout_evaluate(&c));
}

static void test_proven_credentials_with_sta_down_tear_down_after_timeout(void)
{
    /* §14 allows no exception: a validation succeeded (BUG-238 then drops
     * the STA on purpose) and the user walked away without Reboot, or proven
     * credentials meet a router that is off. BUG-22 fires as on develop. */
    ap_timeout_ctx_t c = provisioned_idle();
    c.sta_connected = false;
    TEST_ASSERT_EQUAL(AP_TIMEOUT_TEARDOWN, ap_timeout_evaluate(&c));
    c.idle_ms = TIMEOUT_MS;             /* not before the window ends */
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_ACTIVE, ap_timeout_evaluate(&c));
}

static void test_station_wins_whether_or_not_credentials_are_proven(void)
{
    /* SP-071: an associated client keeps the AP ahead of every SP-01 input. */
    ap_timeout_ctx_t c = provisioned_idle();
    c.stations = 1;
    for (int proven = 0; proven <= 1; proven++) {
        for (int sta = 0; sta <= 1; sta++) {
            c.creds_proven = proven;
            c.sta_connected = sta;
            TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_STATION, ap_timeout_evaluate(&c));
        }
    }
}

static void test_unprovisioned_ignores_the_proof(void)
{
    ap_timeout_ctx_t c = provisioned_idle();
    c.has_credentials = false;
    c.sta_connected = false;
    c.creds_proven = false;
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_UNPROVISIONED, ap_timeout_evaluate(&c));
}

/* ---- BUG-320 (2): an associated client is activity ------------------- */

static void test_associated_station_keeps_the_ap_and_resets_timer(void)
{
    /* The 22:20:20 case from the ticket: the timer fired and kicked a
     * still-associated phone off. */
    ap_timeout_ctx_t c = provisioned_idle();
    c.stations = 1;
    ap_timeout_verdict_t v = ap_timeout_evaluate(&c);
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_STATION, v);
    TEST_ASSERT_TRUE(ap_timeout_verdict_resets_timer(v));
}

static void test_station_leaving_restarts_the_clock_not_the_teardown(void)
{
    /* After a station leaves, the AP gets a full timeout window before
     * teardown, because the verdict reset the timer while it was there. */
    ap_timeout_ctx_t c = provisioned_idle();
    c.stations = 0;
    c.idle_ms = 1000;                   /* timer was reset a second ago */
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_ACTIVE, ap_timeout_evaluate(&c));
}

/* ---- Existing behaviours preserved ---------------------------------- */

static void test_download_in_flight_keeps_and_resets(void)
{
    ap_timeout_ctx_t c = provisioned_idle();
    c.download_active = true;
    ap_timeout_verdict_t v = ap_timeout_evaluate(&c);
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_DOWNLOADING, v);
    TEST_ASSERT_TRUE(ap_timeout_verdict_resets_timer(v));
}

static void test_timeout_zero_disables(void)
{
    ap_timeout_ctx_t c = provisioned_idle();
    c.timeout_ms = 0;
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_DISABLED, ap_timeout_evaluate(&c));
}

static void test_null_context_is_keep(void)
{
    TEST_ASSERT_EQUAL(AP_TIMEOUT_KEEP_DISABLED, ap_timeout_evaluate(NULL));
}

static void test_only_keep_verdicts_with_a_live_reason_reset_the_timer(void)
{
    TEST_ASSERT_FALSE(ap_timeout_verdict_resets_timer(AP_TIMEOUT_KEEP_ACTIVE));
    TEST_ASSERT_FALSE(ap_timeout_verdict_resets_timer(AP_TIMEOUT_KEEP_UNPROVISIONED));
    TEST_ASSERT_FALSE(ap_timeout_verdict_resets_timer(AP_TIMEOUT_KEEP_STA_DOWN));
    TEST_ASSERT_FALSE(ap_timeout_verdict_resets_timer(AP_TIMEOUT_TEARDOWN));
}

static void test_names_are_stable_and_distinct(void)
{
    TEST_ASSERT_EQUAL_STRING("teardown", ap_timeout_verdict_name(AP_TIMEOUT_TEARDOWN));
    TEST_ASSERT_EQUAL_STRING("keep-unprovisioned",
                             ap_timeout_verdict_name(AP_TIMEOUT_KEEP_UNPROVISIONED));
    TEST_ASSERT_EQUAL_STRING("keep-sta-down",
                             ap_timeout_verdict_name(AP_TIMEOUT_KEEP_STA_DOWN));
    TEST_ASSERT_EQUAL_STRING("keep-station", ap_timeout_verdict_name(AP_TIMEOUT_KEEP_STATION));
    TEST_ASSERT_EQUAL_STRING("unknown", ap_timeout_verdict_name((ap_timeout_verdict_t)99));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_provisioned_idle_unassociated_tears_down);
    RUN_TEST(test_recent_activity_keeps_the_ap);
    RUN_TEST(test_no_credentials_never_tears_down);
    RUN_TEST(test_unproven_credentials_without_sta_never_tear_down);
    RUN_TEST(test_validation_in_flight_keeps_the_ap);
    RUN_TEST(test_proven_credentials_with_sta_down_tear_down_after_timeout);
    RUN_TEST(test_station_wins_whether_or_not_credentials_are_proven);
    RUN_TEST(test_unprovisioned_ignores_the_proof);
    RUN_TEST(test_associated_station_keeps_the_ap_and_resets_timer);
    RUN_TEST(test_station_leaving_restarts_the_clock_not_the_teardown);
    RUN_TEST(test_download_in_flight_keeps_and_resets);
    RUN_TEST(test_timeout_zero_disables);
    RUN_TEST(test_null_context_is_keep);
    RUN_TEST(test_only_keep_verdicts_with_a_live_reason_reset_the_timer);
    RUN_TEST(test_names_are_stable_and_distinct);
    return UNITY_END();
}
