// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — REST API core functions
 *
 * The lamp-control half of the API: state, effects, presets, config, notify,
 * pixels, and the two rebooting routes. Each is a transport-neutral core
 * function (api_route_match.h) — JSON in, JSON out, HTTP status returned —
 * wired into api_routes[] in api_core.c and reachable over both HTTP and USB.
 *
 * The Wi-Fi setup and log routes live in web_server.c; the update routes in
 * api_update.c. All of them appear in the one table.
 */

#pragma once

#include "api_route_match.h"

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

int api_core_get_state(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_state(const char *path, const cJSON *body, api_out_t *out);
int api_core_get_effects(const char *path, const cJSON *body, api_out_t *out);
int api_core_get_info(const char *path, const cJSON *body, api_out_t *out);
int api_core_get_presets(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_preset(const char *path, const cJSON *body, api_out_t *out);
int api_core_activate_preset(const char *path, const cJSON *body, api_out_t *out);
int api_core_delete_preset(const char *path, const cJSON *body, api_out_t *out);
int api_core_get_config(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_config(const char *path, const cJSON *body, api_out_t *out);
int api_core_get_notify(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_notify(const char *path, const cJSON *body, api_out_t *out);
int api_core_delete_notify(const char *path, const cJSON *body, api_out_t *out);
int api_core_get_pixels(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_pixels(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_factory_reset(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_reboot(const char *path, const cJSON *body, api_out_t *out);

/** The `thermal` object of GET /api/info — status, temp_c, cap_pct. Shared
 *  with the USB `thermal` event (BUG-318) so the two cannot differ. */
cJSON *api_core_thermal_json(void);

/* BUG-26: the stored crash image (api_coredump.c). HTTP-only — see the
 * API_RT_HTTP_ONLY flag on their rows in api_core.c. */
int api_core_get_coredump(const char *path, const cJSON *body, api_out_t *out);
int api_core_delete_coredump(const char *path, const cJSON *body, api_out_t *out);

/**
 * BUG-26: whether the coredump partition holds a valid image. Decided once
 * at boot by api_coredump_boot_check() and cleared by the DELETE route —
 * an image can only appear through a panic, and a panic reboots, so the
 * cached answer is never stale. Lazily computed if asked before boot check.
 */
bool api_coredump_present(void);

/**
 * BUG-26: run the integrity check once at boot, cache the answer, and write
 * "Core dump stored (N bytes)" to the event log when an image is waiting,
 * so GET /api/log tells support a dump exists before anyone thinks to ask.
 * Call after lamp_reset_reason_report(), so the log reads reason, then dump.
 */
void api_coredump_boot_check(void);

#if CONFIG_SMARTLAMP_TEST_API
int api_core_post_mock_temp(const char *path, const cJSON *body, api_out_t *out);
int api_core_get_debug_output_pixels(const char *path, const cJSON *body, api_out_t *out);
#endif

#ifdef __cplusplus
}
#endif
