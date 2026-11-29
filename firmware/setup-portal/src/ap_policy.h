// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal AP inactivity policy (BUG-22 / BUG-320)
 *
 * The pure decision behind ap_timeout_task(): given what the portal can
 * observe each second, should the captive AP be torn down now?
 *
 * BUG-22 added the teardown as a security feature: a *provisioned* lamp
 * holds home Wi-Fi credentials, and an open AP that stays up forever is a
 * door to them. BUG-320 found the two ways that rule strands a customer:
 *   1. an UNPROVISIONED lamp has nothing to protect and the AP is its only
 *      way in — tearing it down leaves the device unreachable until a power
 *      cycle, with no recovery path;
 *   2. "activity" meant HTTP only, so a phone that is associated and trying
 *      (stuck in DHCP, or only sending DNS) looked idle and was kicked off.
 *
 * Pure function, no ESP-IDF: host-tested in
 * firmware/tests/host/test_portal_ap_policy.c. main.c gathers the inputs.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool     has_credentials;   /**< NVS holds a Wi-Fi SSID (provisioned or mid-setup) */
    bool     sta_connected;     /**< STA interface is associated and holds an IP (SP-01) */
    bool     creds_proven;      /**< the stored credentials have connected since they were written (SP-01) */
    int      stations;          /**< clients currently associated to the AP */
    bool     download_active;   /**< OTA download in flight (its own AP handling) */
    uint32_t idle_ms;           /**< time since the last HTTP/DNS/association activity */
    uint32_t timeout_ms;        /**< CONFIG_SMARTLAMP_AP_TIMEOUT_SEC * 1000; 0 = disabled */
} ap_timeout_ctx_t;

typedef enum {
    AP_TIMEOUT_KEEP_DISABLED = 0,  /**< timeout is configured off */
    AP_TIMEOUT_KEEP_UNPROVISIONED, /**< no credentials: nothing to protect, AP is the only way in */
    AP_TIMEOUT_KEEP_DOWNLOADING,   /**< download task owns the AP while it runs */
    AP_TIMEOUT_KEEP_STATION,       /**< a client is associated — that IS activity */
    AP_TIMEOUT_KEEP_STA_DOWN,      /**< credentials not yet proven and STA not connected — AP is the only way in */
    AP_TIMEOUT_KEEP_ACTIVE,        /**< recent activity, timer not expired */
    AP_TIMEOUT_TEARDOWN,           /**< provisioned, STA up or credentials proven, idle, nobody associated: BUG-22 fires */
} ap_timeout_verdict_t;

/** Decide. Order of precedence is the enum order above. */
ap_timeout_verdict_t ap_timeout_evaluate(const ap_timeout_ctx_t *ctx);

/** True when the verdict keeps the timer at zero (a station is activity). */
bool ap_timeout_verdict_resets_timer(ap_timeout_verdict_t v);

/** Stable machine-readable name (surfaced by the test API). */
const char *ap_timeout_verdict_name(ap_timeout_verdict_t v);

#ifdef __cplusplus
}
#endif
