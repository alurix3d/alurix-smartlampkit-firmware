// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal STA connect/disconnect state machine
 * (BUG-241, BUG-500)
 *
 * The ESP-IDF Wi-Fi driver rejects esp_wifi_set_config(WIFI_IF_STA, ...) with
 * ESP_ERR_WIFI_STATE and esp_wifi_connect() with ESP_ERR_WIFI_CONN (0x3007)
 * whenever the STA is already mid-connect (scanning, authenticating, or
 * retrying in wifi_event_handler). Checking only sta_is_associated() misses
 * that state: a repeat /api/wifi/connect after a 25 s timeout skipped
 * disconnect, ignored the failed set_config, reset s_retry_num to 0, and
 * failed with 0x3007 while keeping the old wrong-password retry loop alive.
 *
 * This module keeps the STA connect/teardown transitions in one place so all
 * three callers (wifi_connect_handler, async_validation_task, reconnect_sta)
 * and wifi_event_handler share one invariant:
 *   - stop_quiet() holds intentional_disconnect true for the entire wait and
 *     caps retry_num so queued disconnect events cannot spawn rogue retries;
 *   - begin_connect() stops any associated OR connecting STA first, checks
 *     esp_wifi_set_config(), recovers once from ESP_ERR_WIFI_STATE /
 *     ESP_ERR_WIFI_CONN, and never resets retry_num until set_config succeeds.
 *
 * Host-tested in firmware/tests/host/test_portal_wifi_connect.c.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_wifi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    volatile bool     intentional_disconnect;
    volatile bool     disconnect_seen;
    volatile bool     connecting;
    volatile int      retry_num;
    volatile int      last_disconnect_reason;
    volatile uint32_t attempt_gen;
} portal_wifi_sta_t;

typedef enum {
    PORTAL_WIFI_DISC_SUPPRESSED = 0,
    PORTAL_WIFI_DISC_AUTH_FAIL,
    PORTAL_WIFI_DISC_RETRY,
    PORTAL_WIFI_DISC_RETRY_EXHAUSTED,
} portal_wifi_disc_action_t;

typedef struct {
    bool      (*is_associated)(void);
    void      (*latch_ap_channel)(void);
    esp_err_t (*disconnect)(void);
    void      (*delay_ms)(uint32_t ms);
    void      (*clear_event_bits)(void);
    esp_err_t (*set_config)(void *cfg);
    esp_err_t (*connect)(void);
} portal_wifi_hal_t;

/** Reset all STA connect tracking fields to their boot defaults. */
void portal_wifi_sta_init(portal_wifi_sta_t *st);

/** Record IP_EVENT_STA_GOT_IP: connection succeeded, retries reset. */
void portal_wifi_sta_on_connected(portal_wifi_sta_t *st);

/**
 * Decide how wifi_event_handler should react to WIFI_EVENT_STA_DISCONNECTED.
 * Caller clears WIFI_CONNECTED_BIT before calling this.
 */
portal_wifi_disc_action_t portal_wifi_sta_on_disconnect(
    portal_wifi_sta_t *st, int reason, int max_retry);

/**
 * Stop any active or in-progress STA connection quietly without triggering
 * event-handler retries, wait up to 1 s for the disconnect event, and clear
 * event bits.
 */
void portal_wifi_sta_stop_quiet(
    portal_wifi_sta_t *st, int max_retry, const portal_wifi_hal_t *hal);

/**
 * Prepare the STA (stopping any associated or mid-connect attempt first),
 * apply sta_cfg (checking its return code), and start esp_wifi_connect().
 * Recovers once from ESP_ERR_WIFI_STATE or ESP_ERR_WIFI_CONN via stop_quiet.
 * Writes the new attempt generation to *out_gen when non-NULL so a caller
 * whose wait times out can tell whether a newer attempt superseded it.
 */
esp_err_t portal_wifi_sta_begin_connect(
    portal_wifi_sta_t *st,
    void *sta_cfg,
    bool connected_bit,
    int max_retry,
    const portal_wifi_hal_t *hal,
    uint32_t *out_gen);

#ifdef __cplusplus
}
#endif
