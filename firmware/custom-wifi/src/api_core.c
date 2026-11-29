// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Transport-neutral API core (BUG-157)
 *
 * See api_core.h. This file holds the one route table and the one mutex.
 *
 * ── The table is a contract, not a convenience ───────────────────────────
 * Adding an endpoint here makes it reachable over HTTP *and* USB, and
 * test_api_doc_contract.py fails the build if the set of production routes
 * here and the summary table in
 * docs/user-facing-documentation/alurix-local-wifi-api.md disagree in either
 * direction. Keep one route per line in the literal form below — that test
 * parses this file.
 *
 * `/` and `/setup` are deliberately absent: they serve HTML, are not API, and
 * are registered directly by web_server.c.
 */

#include "api_core.h"
#include "api_handlers.h"
#include "api_update.h"
#include "web_server.h"
#include "lamp_ota_download.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "esp_log.h"

static const char *TAG = "api-core";

static SemaphoreHandle_t s_api_lock = NULL;

/* Body sizes are the buffer sizes the pre-refactor handlers used, so the
 * accept/reject boundary is byte-identical: a body must be strictly smaller
 * than max_body. */
const api_route_t api_routes[] = {
    { API_GET,    "/api/state",                  api_core_get_state,          0,   0 },
    { API_POST,   "/api/state",                  api_core_post_state,         512, API_RT_BODY_REQUIRED },
    { API_GET,    "/api/effects",                api_core_get_effects,        0,   0 },
    { API_GET,    "/api/presets",                api_core_get_presets,        0,   0 },
    { API_POST,   "/api/presets/:slot",          api_core_post_preset,        512, API_RT_BODY_REQUIRED },
    { API_POST,   "/api/presets/:slot/activate", api_core_activate_preset,    0,   0 },
    { API_DELETE, "/api/presets/:slot",          api_core_delete_preset,      0,   0 },
    { API_GET,    "/api/pixels",                 api_core_get_pixels,         0,   0 },
    { API_POST,   "/api/pixels",                 api_core_post_pixels,        512, API_RT_BODY_REQUIRED },
    { API_GET,    "/api/notify",                 api_core_get_notify,         0,   0 },
    { API_POST,   "/api/notify",                 api_core_post_notify,        256, API_RT_BODY_REQUIRED },
    { API_DELETE, "/api/notify",                 api_core_delete_notify,      128, API_RT_BODY_REQUIRED },
    { API_GET,    "/api/info",                   api_core_get_info,           0,   0 },
    { API_GET,    "/api/config",                 api_core_get_config,         0,   0 },
    { API_POST,   "/api/config",                 api_core_post_config,        256, API_RT_BODY_REQUIRED },
    { API_POST,   "/api/reboot",                 api_core_post_reboot,        0,   API_RT_REBOOTS },
    { API_POST,   "/api/factory_reset",          api_core_post_factory_reset, 128, API_RT_BODY_REQUIRED | API_RT_REBOOTS },
    { API_GET,    "/api/log",                    api_core_get_log,            0,   API_RT_TEXT },
    { API_GET,    "/api/wifi/scan",              api_core_get_wifi_scan,      0,   0 },
    { API_POST,   "/api/wifi/connect",           api_core_post_wifi_connect,  256, API_RT_REBOOTS },

    /* BUG-26: the stored crash image. HTTP-only — the USB envelope frames
     * one JSON line per response and a binary ELF cannot ride in it, so the
     * USB transport answers 405 "HTTP only" (the one documented exception
     * to transport parity, api-doc §5.4). */
    { API_GET,    "/api/coredump",               api_core_get_coredump,       0,   API_RT_BLOB | API_RT_HTTP_ONLY },
    { API_DELETE, "/api/coredump",               api_core_delete_coredump,    0,   API_RT_HTTP_ONLY },

    /* Update client (BUG-11 / BUG-31). Out of the user doc by decision (Q8),
     * allowlisted in the contract test, reachable over both transports. */
    { API_GET,    "/api/update/status",          api_core_get_update_status,  0,   0 },
    { API_POST,   "/api/update/check",           api_core_post_update_check,  128, 0 },
    { API_POST,   "/api/update/dismiss",         api_core_post_update_dismiss, 128, 0 },
    { API_POST,   "/api/update/install",         api_core_post_update_install, 0,  0 },
    { API_POST,   "/api/update/cancel",          api_core_post_update_cancel,  0,  0 },

#if CONFIG_SMARTLAMP_TEST_API
    { API_POST,   "/api/debug/mock_temp",        api_core_post_mock_temp,     128, API_RT_BODY_REQUIRED | API_RT_TEST_API },
    { API_GET,    "/api/debug/output_pixels",    api_core_get_debug_output_pixels, 0, API_RT_TEST_API },
#endif
};

const size_t api_route_count = sizeof(api_routes) / sizeof(api_routes[0]);

esp_err_t api_core_init(void)
{
    if (s_api_lock != NULL) {
        return ESP_OK;
    }
    s_api_lock = xSemaphoreCreateMutex();
    if (s_api_lock == NULL) {
        ESP_LOGE(TAG, "Failed to create API mutex");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "API core ready (%u routes)", (unsigned)api_route_count);
    return ESP_OK;
}

int api_core_invoke(const api_route_t *route, const char *path,
                    const cJSON *body, api_out_t *out)
{
    if (route == NULL || route->fn == NULL || out == NULL) {
        return 500;
    }

    *out = (api_out_t){ 0 };

    /* BUG-347: nothing that reboots the lamp runs while a firmware download
     * is in flight — one check here covers every route and both transports.
     * 409 with a literal body, the same shape as any other refusal. */
    const char *refusal = api_route_reboot_refusal(route,
                                                   lamp_ota_download_in_progress());
    if (refusal != NULL) {
        out->err = refusal;
        return 409;
    }

    /* A transport that runs before api_core_init() is a programming error, not
     * a runtime condition — but serialising nothing beats crashing on a NULL
     * handle, so fall through unlocked and say so once. */
    if (s_api_lock == NULL) {
        ESP_LOGW(TAG, "API mutex missing — dispatching unserialised");
        return route->fn(path, body, out);
    }

    xSemaphoreTake(s_api_lock, portMAX_DELAY);
    int status = route->fn(path, body, out);
    xSemaphoreGive(s_api_lock);

    return status;
}
