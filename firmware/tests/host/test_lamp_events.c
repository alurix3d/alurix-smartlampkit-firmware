// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — ESPHome thermal event NVS log tests (EH-07)
 *
 * REQ §13.3: thermal events are recorded for diagnostics. lamp_events.h's
 * append_thermal_event() (ESPHome, and the pcb-test harness) and the static
 * append_thermal_event() in thermal_manager.c (custom-wifi, zigbee) write the
 * same NVS_KEY_THERMAL_LOGS blob in NVS_NS_THERMAL. Before EH-07 the ESPHome
 * writer inserted the newest entry at index 0 and always stored a padded
 * 20-entry blob, while thermal_manager.c appends oldest-first and stores
 * count * sizeof(entry) — so a board that switched protocol read the other
 * firmware's log back in the wrong order with zero-filled phantom entries.
 *
 * These cases pin lamp_events.h to thermal_manager.c's layout: entry size,
 * oldest-first order, a variable-length blob, the 20-entry FIFO, and uptime
 * seconds when there is no wall-clock time.
 */

#include "unity.h"
#include "esp_err.h"
#include "nvs.h"
#include "esp_timer.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#ifndef ESP_ERR_NVS_INVALID_LENGTH
#define ESP_ERR_NVS_INVALID_LENGTH 0x110c
#endif

/* ---- In-memory NVS: one blob ------------------------------------------ */

static uint8_t s_blob[4096];
static size_t  s_blob_len;
static char    s_ns[32];
static char    s_key[32];

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    (void)mode;
    snprintf(s_ns, sizeof(s_ns), "%s", ns);
    *h = 1;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h) { (void)h; }

esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *l)
{
    (void)h;
    if (s_blob_len == 0 || strcmp(k, s_key) != 0) return ESP_ERR_NVS_NOT_FOUND;
    /* ESP-IDF: a buffer smaller than the blob is an error, not a truncation. */
    if (*l < s_blob_len) return ESP_ERR_NVS_INVALID_LENGTH;
    memcpy(v, s_blob, s_blob_len);
    *l = s_blob_len;
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t l)
{
    (void)h;
    snprintf(s_key, sizeof(s_key), "%s", k);
    memcpy(s_blob, v, l);
    s_blob_len = l;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }

#include "lamp_events.h"

/* thermal_manager.c's entry, field for field (its typedef is file-static). */
typedef struct {
    uint32_t timestamp_s;
    float    temp_c;
    uint8_t  cap_pct;
    char     reason[16];
} shared_thermal_event_t;

static const thermal_event_t *entries(void) { return (const thermal_event_t *)s_blob; }
static int entry_count(void) { return (int)(s_blob_len / sizeof(thermal_event_t)); }

void setUp(void)
{
    s_blob_len = 0;
    s_key[0] = '\0';
    g_mock_esp_timer_us = 0;
}

void tearDown(void) {}

void test_entry_layout_matches_thermal_manager(void)
{
    TEST_ASSERT_EQUAL_UINT(sizeof(shared_thermal_event_t), sizeof(thermal_event_t));
    TEST_ASSERT_EQUAL_UINT(offsetof(shared_thermal_event_t, cap_pct),
                           offsetof(thermal_event_t, cap_percent));
    TEST_ASSERT_EQUAL_UINT(offsetof(shared_thermal_event_t, reason),
                           offsetof(thermal_event_t, reason));
}

void test_first_event_is_one_entry_in_the_shared_key(void)
{
    append_thermal_event(1700000000u, 61.5f, 99, "throttle_down");
    TEST_ASSERT_EQUAL_STRING(NVS_NS_THERMAL, s_ns);
    TEST_ASSERT_EQUAL_STRING(NVS_KEY_THERMAL_LOGS, s_key);
    TEST_ASSERT_EQUAL_INT(1, entry_count());   /* not a padded 20 */
    TEST_ASSERT_EQUAL_UINT32(1700000000u, entries()[0].timestamp);
    TEST_ASSERT_EQUAL_UINT8(99, entries()[0].cap_percent);
    TEST_ASSERT_EQUAL_STRING("throttle_down", entries()[0].reason);
}

void test_events_are_stored_oldest_first(void)
{
    append_thermal_event(100, 61.0f, 99, "first");
    append_thermal_event(200, 62.0f, 98, "second");
    TEST_ASSERT_EQUAL_INT(2, entry_count());
    TEST_ASSERT_EQUAL_STRING("first",  entries()[0].reason);
    TEST_ASSERT_EQUAL_STRING("second", entries()[1].reason);
}

void test_a_full_log_drops_the_oldest(void)
{
    char reason[16];
    for (int i = 0; i < 25; i++) {
        snprintf(reason, sizeof(reason), "ev_%d", i);
        append_thermal_event(100 + i, 60.0f, 50, reason);
    }
    TEST_ASSERT_EQUAL_INT(MAX_THERMAL_EVENTS, entry_count());
    TEST_ASSERT_EQUAL_STRING("ev_5",  entries()[0].reason);
    TEST_ASSERT_EQUAL_STRING("ev_24", entries()[MAX_THERMAL_EVENTS - 1].reason);
}

void test_appends_after_a_log_thermal_manager_wrote(void)
{
    /* A board that ran custom-wifi first: its two entries stay, in order. */
    shared_thermal_event_t prior[2] = {
        { 10, 61.0f, 99, "throttle_dn" },
        { 20, 58.0f, 100, "throttle_up" },
    };
    nvs_set_blob(1, NVS_KEY_THERMAL_LOGS, prior, sizeof(prior));
    append_thermal_event(30, 81.0f, 0, "emerg_shutdown");
    TEST_ASSERT_EQUAL_INT(3, entry_count());
    TEST_ASSERT_EQUAL_STRING("throttle_dn",    entries()[0].reason);
    TEST_ASSERT_EQUAL_STRING("throttle_up",    entries()[1].reason);
    TEST_ASSERT_EQUAL_STRING("emerg_shutdown", entries()[2].reason);
}

void test_no_wall_clock_falls_back_to_uptime_seconds(void)
{
    g_mock_esp_timer_us = 42LL * 1000000LL + 999999LL;
    append_thermal_event(0, 61.5f, 99, "throttle_down");
    TEST_ASSERT_EQUAL_UINT32(42, entries()[0].timestamp);
}

void test_long_reason_is_truncated_and_terminated(void)
{
    append_thermal_event(1, 60.0f, 50, "a_reason_longer_than_sixteen");
    TEST_ASSERT_EQUAL_UINT8('\0', entries()[0].reason[15]);
    TEST_ASSERT_EQUAL_INT(15, (int)strlen(entries()[0].reason));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_entry_layout_matches_thermal_manager);
    RUN_TEST(test_first_event_is_one_entry_in_the_shared_key);
    RUN_TEST(test_events_are_stored_oldest_first);
    RUN_TEST(test_a_full_log_drops_the_oldest);
    RUN_TEST(test_appends_after_a_log_thermal_manager_wrote);
    RUN_TEST(test_no_wall_clock_falls_back_to_uptime_seconds);
    RUN_TEST(test_long_reason_is_truncated_and_terminated);
    return UNITY_END();
}
