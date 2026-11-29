// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Update REST API (BUG-11 / BUG-31)
 *
 * Additive REST surface for the OTA update client (fw_update_check):
 *
 *   GET  /api/update/status   — full client + install-progress snapshot
 *   POST /api/update/check    — trigger a check ({"force":true} bypasses
 *                               the daily cap; the web UI fires the
 *                               non-forced form on page load, D6.1)
 *   POST /api/update/dismiss  — {"version":"X.Y.Z"} hide that version's
 *                               banner persistently (D6.2)
 *   POST /api/update/install  — download + install the available update
 *                               into the inactive slot (D6.3–D6.5)
 *
 * Existing endpoints and fields are untouched.
 *
 * These are transport-neutral core functions (api_route_match.h), wired into
 * api_routes[] in api_core.c. They are deliberately absent from the
 * user-facing API reference (Q8) and allowlisted in test_api_doc_contract.py,
 * but they are reachable over USB like any other route.
 */

#pragma once

#include "api_route_match.h"

#ifdef __cplusplus
extern "C" {
#endif

int api_core_get_update_status(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_update_check(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_update_dismiss(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_update_install(const char *path, const cJSON *body, api_out_t *out);
/** POST /api/update/cancel (BUG-347): stop a running download. 409 when none
 *  is running; otherwise the status document with "status": "cancelling" —
 *  the engine ends the transfer at its next safe point (state → error,
 *  "Download canceled by user") and the LED cap is restored on that path. */
int api_core_post_update_cancel(const char *path, const cJSON *body, api_out_t *out);

#ifdef __cplusplus
}
#endif
