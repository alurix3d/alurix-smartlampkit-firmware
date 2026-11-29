// SPDX-License-Identifier: GPL-3.0-only
#ifndef WEB_SERVER_H
#define WEB_SERVER_H

#include "esp_err.h"
#include "esp_http_server.h"

#include "api_route_match.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the HTTP web server.
 * Registers setup wizard routes (captive portal) and REST API routes.
 */
esp_err_t web_server_start(void);

/**
 * @brief Get the HTTP server handle for external route registration.
 * Returns NULL if the server has not been started.
 */
httpd_handle_t web_server_get_handle(void);

/* Core functions for the three API routes this file owns. Registered through
 * api_routes[] in api_core.c like every other endpoint — the Wi-Fi setup pair
 * and the event-log stream (the API's one text/plain route). */
int api_core_get_wifi_scan(const char *path, const cJSON *body, api_out_t *out);
int api_core_post_wifi_connect(const char *path, const cJSON *body, api_out_t *out);
int api_core_get_log(const char *path, const cJSON *body, api_out_t *out);

#ifdef __cplusplus
}
#endif

#endif // WEB_SERVER_H
