// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal AP inactivity policy (BUG-320).
 * See ap_policy.h. Pure; host-tested.
 */

#include "ap_policy.h"

#include <stddef.h>

ap_timeout_verdict_t ap_timeout_evaluate(const ap_timeout_ctx_t *ctx)
{
    if (ctx == NULL || ctx->timeout_ms == 0) {
        return AP_TIMEOUT_KEEP_DISABLED;
    }
    if (!ctx->has_credentials) {
        return AP_TIMEOUT_KEEP_UNPROVISIONED;
    }
    if (ctx->download_active) {
        return AP_TIMEOUT_KEEP_DOWNLOADING;
    }
    if (ctx->stations > 0) {
        return AP_TIMEOUT_KEEP_STATION;
    }
    /* SP-01: only credentials that have never connected keep the AP. Once
     * they have, BUG-22's teardown applies even with the STA down (BUG-238
     * drops it after a validation, or the router is off): §14 allows no
     * other exception. */
    if (!ctx->sta_connected && !ctx->creds_proven) {
        return AP_TIMEOUT_KEEP_STA_DOWN;
    }
    if (ctx->idle_ms <= ctx->timeout_ms) {
        return AP_TIMEOUT_KEEP_ACTIVE;
    }
    return AP_TIMEOUT_TEARDOWN;
}

bool ap_timeout_verdict_resets_timer(ap_timeout_verdict_t v)
{
    return v == AP_TIMEOUT_KEEP_DOWNLOADING || v == AP_TIMEOUT_KEEP_STATION;
}

const char *ap_timeout_verdict_name(ap_timeout_verdict_t v)
{
    switch (v) {
        case AP_TIMEOUT_KEEP_DISABLED:      return "keep-disabled";
        case AP_TIMEOUT_KEEP_UNPROVISIONED: return "keep-unprovisioned";
        case AP_TIMEOUT_KEEP_DOWNLOADING:   return "keep-downloading";
        case AP_TIMEOUT_KEEP_STATION:       return "keep-station";
        case AP_TIMEOUT_KEEP_STA_DOWN:      return "keep-sta-down";
        case AP_TIMEOUT_KEEP_ACTIVE:        return "keep-active";
        case AP_TIMEOUT_TEARDOWN:           return "teardown";
        default:                            return "unknown";
    }
}
