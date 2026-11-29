// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal STA connect/disconnect state machine
 * host unit tests (BUG-241, BUG-500)
 *
 * REQ §6 (Setup Portal): a repeat /api/wifi/connect (or validation / boot
 * reconnect) arriving while the STA is already connecting or retrying must
 * stop the prior attempt cleanly, check esp_wifi_set_config(), and never
 * fail with 0x3007 while resetting the prior wrong-password retry budget.
 */

#include "unity.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "portal_wifi_connect.h"

/* ---- Recording HAL ---------------------------------------------------- */

static portal_wifi_sta_t s_sta;
static bool      s_associated;
static bool      s_driver_connecting;
static int       s_latch_calls;
static int       s_disconnect_calls;
static int       s_delay_calls;
static int       s_clear_bits_calls;
static int       s_set_config_calls;
static int       s_connect_calls;
static esp_err_t s_set_config_results[4];
static int       s_set_config_idx;
static esp_err_t s_connect_results[4];
static int       s_connect_idx;
static bool      s_emit_disconnect_on_stop;
static int       s_extra_disconnects_on_stop;
static char      s_last_ssid[33];

static bool mock_is_associated(void)
{
    return s_associated;
}

static void mock_latch_ap_channel(void)
{
    s_latch_calls++;
}

static esp_err_t mock_disconnect(void)
{
    s_disconnect_calls++;
    s_associated = false;
    s_driver_connecting = false;
    if (s_emit_disconnect_on_stop) {
        /* Simulate the driver posting WIFI_EVENT_STA_DISCONNECTED (plus any
         * in-flight AP disconnect queued ahead of it). */
        for (int i = 0; i < 1 + s_extra_disconnects_on_stop; i++) {
            portal_wifi_disc_action_t act =
                portal_wifi_sta_on_disconnect(&s_sta, 205, 5);
            TEST_ASSERT_EQUAL_INT(PORTAL_WIFI_DISC_SUPPRESSED, act);
        }
    }
    return ESP_OK;
}

static void mock_delay_ms(uint32_t ms)
{
    (void)ms;
    s_delay_calls++;
}

static void mock_clear_event_bits(void)
{
    s_clear_bits_calls++;
}

static esp_err_t mock_set_config(void *cfg)
{
    s_set_config_calls++;
    esp_err_t r = s_set_config_results[s_set_config_idx < 4 ? s_set_config_idx++ : 3];
    if (r == ESP_OK && s_driver_connecting) {
        return ESP_ERR_WIFI_STATE;
    }
    if (r == ESP_OK) {
        strncpy(s_last_ssid, (const char *)cfg, sizeof(s_last_ssid) - 1);
        s_last_ssid[sizeof(s_last_ssid) - 1] = '\0';
    }
    return r;
}

static esp_err_t mock_connect(void)
{
    s_connect_calls++;
    esp_err_t r = s_connect_results[s_connect_idx < 4 ? s_connect_idx++ : 3];
    if (r == ESP_OK && s_driver_connecting) {
        return ESP_ERR_WIFI_CONN;
    }
    if (r == ESP_OK) {
        s_driver_connecting = true;
    }
    return r;
}

static const portal_wifi_hal_t s_hal = {
    .is_associated    = mock_is_associated,
    .latch_ap_channel = mock_latch_ap_channel,
    .disconnect       = mock_disconnect,
    .delay_ms         = mock_delay_ms,
    .clear_event_bits = mock_clear_event_bits,
    .set_config       = mock_set_config,
    .connect          = mock_connect,
};

void setUp(void)
{
    portal_wifi_sta_init(&s_sta);
    s_associated = false;
    s_driver_connecting = false;
    s_latch_calls = s_disconnect_calls = s_delay_calls = 0;
    s_clear_bits_calls = s_set_config_calls = s_connect_calls = 0;
    for (int i = 0; i < 4; i++) {
        s_set_config_results[i] = ESP_OK;
        s_connect_results[i] = ESP_OK;
    }
    s_set_config_idx = s_connect_idx = 0;
    s_emit_disconnect_on_stop = true;
    s_extra_disconnects_on_stop = 0;
    memset(s_last_ssid, 0, sizeof(s_last_ssid));
}

void tearDown(void) {}

/* BUG-500: repeat /api/wifi/connect while STA is mid-connect (not yet
 * associated, e.g. retrying reasons 202/205) must stop the prior attempt first
 * so set_config and connect both succeed instead of returning 0x3007. */
static void test_repeat_connect_stops_in_progress_attempt(void)
{
    char wrong[] = "WrongNet";
    char right[] = "RightNet";
    uint32_t gen1 = 0, gen2 = 0;

    TEST_ASSERT_EQUAL(ESP_OK,
        portal_wifi_sta_begin_connect(&s_sta, wrong, false, 5, &s_hal, &gen1));
    TEST_ASSERT_TRUE(s_sta.connecting);
    TEST_ASSERT_EQUAL_INT(0, s_disconnect_calls);

    /* Simulate non-auth disconnect reason 205 triggering a retry. */
    TEST_ASSERT_EQUAL_INT(PORTAL_WIFI_DISC_RETRY,
        portal_wifi_sta_on_disconnect(&s_sta, 205, 5));
    TEST_ASSERT_EQUAL_INT(1, s_sta.retry_num);
    TEST_ASSERT_TRUE(s_sta.connecting);
    TEST_ASSERT_FALSE(s_associated);

    /* Second connect arrives while STA is still mid-connect (not associated). */
    TEST_ASSERT_EQUAL(ESP_OK,
        portal_wifi_sta_begin_connect(&s_sta, right, false, 5, &s_hal, &gen2));
    TEST_ASSERT_EQUAL_INT(1, s_disconnect_calls);
    TEST_ASSERT_EQUAL_STRING("RightNet", s_last_ssid);
    TEST_ASSERT_EQUAL_INT(0, s_sta.retry_num);
    TEST_ASSERT_TRUE(s_sta.connecting);
    TEST_ASSERT_EQUAL_UINT32(gen1 + 1, gen2);
}

/* BUG-500: attempt_gen increments monotonically on every begin_connect call
 * (even when set_config fails) and writes *out_gen when non-NULL so superseded
 * waiters can detect that a newer attempt took over. */
static void test_attempt_gen_increments_and_writes_out_gen(void)
{
    char net[] = "GenNet";
    uint32_t g1 = 0, g2 = 0, g3 = 0;

    TEST_ASSERT_EQUAL_UINT32(0, s_sta.attempt_gen);

    TEST_ASSERT_EQUAL(ESP_OK,
        portal_wifi_sta_begin_connect(&s_sta, net, false, 5, &s_hal, &g1));
    TEST_ASSERT_EQUAL_UINT32(1, g1);
    TEST_ASSERT_EQUAL_UINT32(1, s_sta.attempt_gen);

    /* NULL out_gen still increments attempt_gen. */
    TEST_ASSERT_EQUAL(ESP_OK,
        portal_wifi_sta_begin_connect(&s_sta, net, false, 5, &s_hal, NULL));
    TEST_ASSERT_EQUAL_UINT32(2, s_sta.attempt_gen);

    /* Even a failing begin_connect bumps attempt_gen and reports it. */
    s_set_config_results[0] = ESP_ERR_WIFI_STATE;
    s_set_config_results[1] = ESP_ERR_WIFI_STATE;
    s_set_config_idx = 0;
    TEST_ASSERT_EQUAL(ESP_ERR_WIFI_STATE,
        portal_wifi_sta_begin_connect(&s_sta, net, false, 5, &s_hal, &g2));
    TEST_ASSERT_EQUAL_UINT32(3, g2);
    TEST_ASSERT_EQUAL_UINT32(3, s_sta.attempt_gen);

    /* Subsequent healthy connect advances past g2. */
    s_set_config_results[0] = ESP_OK;
    s_set_config_results[1] = ESP_OK;
    s_set_config_idx = 0;
    TEST_ASSERT_EQUAL(ESP_OK,
        portal_wifi_sta_begin_connect(&s_sta, net, false, 5, &s_hal, &g3));
    TEST_ASSERT_EQUAL_UINT32(4, g3);
    TEST_ASSERT_EQUAL_UINT32(4, s_sta.attempt_gen);
}

/* BUG-500: if the driver still reports ESP_ERR_WIFI_STATE on set_config (e.g.
 * a connect started outside our local flag), stop quietly and retry once. */
static void test_set_config_busy_recovers_via_quiet_disconnect(void)
{
    char cfg[] = "RecoverNet";
    s_set_config_results[0] = ESP_ERR_WIFI_STATE;
    s_set_config_results[1] = ESP_OK;

    TEST_ASSERT_EQUAL(ESP_OK,
        portal_wifi_sta_begin_connect(&s_sta, cfg, false, 5, &s_hal, NULL));
    TEST_ASSERT_EQUAL_INT(1, s_disconnect_calls);
    TEST_ASSERT_EQUAL_INT(2, s_set_config_calls);
    TEST_ASSERT_EQUAL_INT(1, s_connect_calls);
    TEST_ASSERT_EQUAL_STRING("RecoverNet", s_last_ssid);
}

/* BUG-500: if set_config fails permanently, do NOT call connect() and do NOT
 * reset retry_num (resetting retry_num on error perpetuated the old attempt). */
static void test_set_config_permanent_error_does_not_reset_retries_or_connect(void)
{
    char cfg[] = "NeverApplied";
    s_sta.retry_num = 4;
    s_set_config_results[0] = ESP_ERR_WIFI_STATE;
    s_set_config_results[1] = ESP_ERR_WIFI_STATE;

    TEST_ASSERT_EQUAL(ESP_ERR_WIFI_STATE,
        portal_wifi_sta_begin_connect(&s_sta, cfg, false, 5, &s_hal, NULL));
    TEST_ASSERT_EQUAL_INT(0, s_connect_calls);
    TEST_ASSERT_GREATER_OR_EQUAL_INT(4, s_sta.retry_num);
    TEST_ASSERT_FALSE(s_sta.connecting);
}

/* BUG-500: if esp_wifi_connect() returns ESP_ERR_WIFI_CONN (0x3007), recover
 * once via stop_quiet + re-apply set_config + connect(). */
static void test_connect_0x3007_recovers_once(void)
{
    char cfg[] = "Retry0x3007";
    s_connect_results[0] = ESP_ERR_WIFI_CONN;
    s_connect_results[1] = ESP_OK;

    TEST_ASSERT_EQUAL(ESP_OK,
        portal_wifi_sta_begin_connect(&s_sta, cfg, false, 5, &s_hal, NULL));
    TEST_ASSERT_EQUAL_INT(1, s_disconnect_calls);
    TEST_ASSERT_EQUAL_INT(2, s_set_config_calls);
    TEST_ASSERT_EQUAL_INT(2, s_connect_calls);
    TEST_ASSERT_TRUE(s_sta.connecting);
}

/* BUG-500: two queued disconnect events during stop_quiet must both be
 * suppressed, and at least one 100 ms tick runs before honoring disconnect_seen
 * so a stale event cannot cause a zero-delay exit ahead of ASSOC_LEAVE. */
static void test_double_disconnect_during_stop_quiet_is_fully_suppressed(void)
{
    s_associated = true;
    s_extra_disconnects_on_stop = 2;

    portal_wifi_sta_stop_quiet(&s_sta, 5, &s_hal);
    TEST_ASSERT_EQUAL_INT(1, s_latch_calls);
    TEST_ASSERT_EQUAL_INT(1, s_delay_calls);
    TEST_ASSERT_FALSE(s_sta.intentional_disconnect);
    TEST_ASSERT_FALSE(s_sta.connecting);
    TEST_ASSERT_EQUAL_INT(5, s_sta.retry_num);
    TEST_ASSERT_EQUAL_INT(1, s_clear_bits_calls);
}

/* BUG-241: if STA was already idle and emits no DISCONNECTED event, stop_quiet
 * exits after the bounded wait and never leaves intentional_disconnect latched. */
static void test_stop_quiet_bounded_when_no_event_arrives(void)
{
    s_emit_disconnect_on_stop = false;

    portal_wifi_sta_stop_quiet(&s_sta, 5, &s_hal);
    TEST_ASSERT_EQUAL_INT(10, s_delay_calls);
    TEST_ASSERT_FALSE(s_sta.intentional_disconnect);
    TEST_ASSERT_FALSE(s_sta.connecting);

    /* Next attempt's real disconnect must NOT be swallowed. */
    s_sta.retry_num = 0;
    TEST_ASSERT_EQUAL_INT(PORTAL_WIFI_DISC_RETRY,
        portal_wifi_sta_on_disconnect(&s_sta, 202, 5));
    TEST_ASSERT_EQUAL_INT(202, s_sta.last_disconnect_reason);
}

static void test_auth_fail_and_retry_exhaustion_clear_connecting(void)
{
    s_sta.connecting = true;
    TEST_ASSERT_EQUAL_INT(PORTAL_WIFI_DISC_AUTH_FAIL,
        portal_wifi_sta_on_disconnect(&s_sta, WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT, 5));
    TEST_ASSERT_FALSE(s_sta.connecting);
    TEST_ASSERT_EQUAL_INT(WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT, s_sta.last_disconnect_reason);

    /* Exhaust retries on reason 205. */
    s_sta.retry_num = 0;
    s_sta.connecting = true;
    for (int i = 0; i < 5; i++) {
        TEST_ASSERT_EQUAL_INT(PORTAL_WIFI_DISC_RETRY,
            portal_wifi_sta_on_disconnect(&s_sta, 205, 5));
        TEST_ASSERT_TRUE(s_sta.connecting);
    }
    TEST_ASSERT_EQUAL_INT(PORTAL_WIFI_DISC_RETRY_EXHAUSTED,
        portal_wifi_sta_on_disconnect(&s_sta, 205, 5));
    TEST_ASSERT_FALSE(s_sta.connecting);
}

static void test_on_connected_clears_connecting_and_retries(void)
{
    s_sta.connecting = true;
    s_sta.retry_num = 3;
    portal_wifi_sta_on_connected(&s_sta);
    TEST_ASSERT_FALSE(s_sta.connecting);
    TEST_ASSERT_EQUAL_INT(0, s_sta.retry_num);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_repeat_connect_stops_in_progress_attempt);
    RUN_TEST(test_attempt_gen_increments_and_writes_out_gen);
    RUN_TEST(test_set_config_busy_recovers_via_quiet_disconnect);
    RUN_TEST(test_set_config_permanent_error_does_not_reset_retries_or_connect);
    RUN_TEST(test_connect_0x3007_recovers_once);
    RUN_TEST(test_double_disconnect_during_stop_quiet_is_fully_suppressed);
    RUN_TEST(test_stop_quiet_bounded_when_no_event_arrives);
    RUN_TEST(test_auth_fail_and_retry_exhaustion_clear_connecting);
    RUN_TEST(test_on_connected_clears_connecting_and_retries);
    return UNITY_END();
}
