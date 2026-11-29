// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal STA connect/disconnect state machine
 * (BUG-241, BUG-500)
 */

#include "portal_wifi_connect.h"

#include <stddef.h>
#include <string.h>

static bool is_auth_fail_reason(int reason)
{
    return (reason == WIFI_REASON_AUTH_EXPIRE) ||
           (reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT) ||
           (reason == WIFI_REASON_MIC_FAILURE) ||
           (reason == WIFI_REASON_HANDSHAKE_TIMEOUT);
}

static bool is_driver_busy_err(esp_err_t err)
{
    return (err == ESP_ERR_WIFI_STATE) || (err == ESP_ERR_WIFI_CONN);
}

void portal_wifi_sta_init(portal_wifi_sta_t *st)
{
    if (st == NULL) {
        return;
    }
    memset((void *)st, 0, sizeof(*st));
}

void portal_wifi_sta_on_connected(portal_wifi_sta_t *st)
{
    if (st == NULL) {
        return;
    }
    st->retry_num = 0;
    st->connecting = false;
}

portal_wifi_disc_action_t portal_wifi_sta_on_disconnect(
    portal_wifi_sta_t *st, int reason, int max_retry)
{
    if (st == NULL) {
        return PORTAL_WIFI_DISC_SUPPRESSED;
    }

    if (st->intentional_disconnect) {
        /* Keep intentional_disconnect latched until stop_quiet() finishes
         * waiting so a second queued disconnect event cannot spawn a retry. */
        st->disconnect_seen = true;
        return PORTAL_WIFI_DISC_SUPPRESSED;
    }

    st->last_disconnect_reason = reason;

    if (is_auth_fail_reason(reason)) {
        st->connecting = false;
        return PORTAL_WIFI_DISC_AUTH_FAIL;
    }

    if (st->retry_num < max_retry) {
        st->retry_num = st->retry_num + 1;
        st->connecting = true;
        return PORTAL_WIFI_DISC_RETRY;
    }

    st->connecting = false;
    return PORTAL_WIFI_DISC_RETRY_EXHAUSTED;
}

void portal_wifi_sta_stop_quiet(
    portal_wifi_sta_t *st, int max_retry, const portal_wifi_hal_t *hal)
{
    if (st == NULL || hal == NULL) {
        return;
    }

    if (hal->is_associated && hal->is_associated()) {
        if (hal->latch_ap_channel) {
            hal->latch_ap_channel();
        }
    }

    st->intentional_disconnect = true;
    st->disconnect_seen = false;
    st->retry_num = max_retry;

    if (hal->disconnect) {
        hal->disconnect();
    }

    /* Always wait at least one 100 ms tick before honoring disconnect_seen so
     * a stale queued disconnect cannot cause a zero-delay exit ahead of
     * esp_wifi_disconnect()'s own ASSOC_LEAVE event; cap at 1 s on idle STA. */
    for (int i = 0; i < 10; i++) {
        if (hal->delay_ms) {
            hal->delay_ms(100);
        }
        if (st->disconnect_seen) {
            break;
        }
    }

    st->intentional_disconnect = false;
    st->connecting = false;

    if (hal->clear_event_bits) {
        hal->clear_event_bits();
    }
}

esp_err_t portal_wifi_sta_begin_connect(
    portal_wifi_sta_t *st,
    void *sta_cfg,
    bool connected_bit,
    int max_retry,
    const portal_wifi_hal_t *hal,
    uint32_t *out_gen)
{
    if (st == NULL || sta_cfg == NULL || hal == NULL ||
        hal->set_config == NULL || hal->connect == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t gen = st->attempt_gen + 1u;
    st->attempt_gen = gen;
    if (out_gen != NULL) {
        *out_gen = gen;
    }

    bool associated = (hal->is_associated != NULL) && hal->is_associated();
    if (connected_bit || associated || st->connecting) {
        portal_wifi_sta_stop_quiet(st, max_retry, hal);
    } else if (hal->clear_event_bits) {
        hal->clear_event_bits();
    }

    st->last_disconnect_reason = 0;
    esp_err_t err = hal->set_config(sta_cfg);
    if (is_driver_busy_err(err)) {
        /* Driver was still mid-connect despite our local flag; force a quiet
         * disconnect and retry once before giving up (BUG-500). */
        portal_wifi_sta_stop_quiet(st, max_retry, hal);
        st->last_disconnect_reason = 0;
        err = hal->set_config(sta_cfg);
    }
    if (err != ESP_OK) {
        /* Never reset retry_num when set_config failed: doing so would
         * perpetuate an earlier failing attempt's retry budget (BUG-500). */
        return err;
    }

    st->retry_num = 0;
    st->connecting = true;
    err = hal->connect();
    if (is_driver_busy_err(err)) {
        portal_wifi_sta_stop_quiet(st, max_retry, hal);
        st->last_disconnect_reason = 0;
        err = hal->set_config(sta_cfg);
        if (err != ESP_OK) {
            st->connecting = false;
            return err;
        }
        st->retry_num = 0;
        st->connecting = true;
        err = hal->connect();
    }

    if (err != ESP_OK) {
        st->connecting = false;
    }
    return err;
}
