// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — HTTP transport for the API core (BUG-157)
 *
 * Walks api_routes[] and registers one generic httpd handler per distinct
 * (method, URI pattern). Everything endpoint-specific lives in the core
 * functions; this file only moves bytes.
 */

#pragma once

#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Register every route in api_routes[] on the given server.
 * Must be called after httpd_start() and after api_core_init().
 */
esp_err_t api_http_register(httpd_handle_t server);

#ifdef __cplusplus
}
#endif
