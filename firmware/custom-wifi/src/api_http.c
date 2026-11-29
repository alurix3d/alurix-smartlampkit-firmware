// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — HTTP transport for the API core (BUG-157)
 *
 * See api_http.h. One generic handler serves every route: read the body per
 * the route's policy, dispatch through api_core_invoke(), send what comes
 * back. Status codes and error message strings are exactly what the
 * per-endpoint httpd handlers produced before the refactor.
 *
 * The one deliberate change (Q1, confirmed per §8): error bodies are
 * JSON. httpd_resp_send_err() sent the message as a bare text/html body; a 400
 * now carries {"error": "<the same message>"} with the same status code. USB
 * does the same, so a client's error handling is transport-independent.
 */

#include "api_http.h"
#include "api_core.h"

#include "esp_log.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lamp_err_str.h"

static const char *TAG = "api-http";

/* Largest max_body in api_routes[]. test_api_doc_contract.py fails the build
 * if a route ever declares more than this. */
#define API_HTTP_MAX_BODY 512

/* --------------------------------------------------------------------- *
 * Small helpers
 * --------------------------------------------------------------------- */

/** httpd wants a literal status line, not a number. */
static const char *status_line(int status)
{
    switch (status) {
    case 200: return "200 OK";
    case 400: return "400 Bad Request";
    case 403: return "403 Forbidden";
    case 404: return "404 Not Found";
    case 405: return "405 Method Not Allowed";
    case 409: return "409 Conflict";
    case 500: return "500 Internal Server Error";
    default:  return "500 Internal Server Error";
    }
}

/** Send {"error": "<msg>"} with the given status. cJSON does the escaping —
 *  at least one message contains quotes ({"confirm": true}). */
static esp_err_t send_error(httpd_req_t *req, int status, const char *msg)
{
    httpd_resp_set_status(req, status_line(status));
    httpd_resp_set_type(req, "application/json");

    cJSON *root = cJSON_CreateObject();
    char  *body = NULL;
    if (root != NULL) {
        cJSON_AddStringToObject(root, "error", msg ? msg : "Error");
        body = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
    }

    if (body == NULL) {
        /* Out of heap on an error path. Send a fixed envelope rather than
         * nothing — a client that only ever sees JSON here stays simple. */
        httpd_resp_send(req, "{\"error\":\"Out of memory\"}", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
    free(body);
    return ESP_OK;
}

/** Chunk sink for text routes — the shape event_log_read_*() already expects. */
static void text_chunk_sink(void *ctx, const char *chunk, size_t len)
{
    httpd_resp_send_chunk((httpd_req_t *)ctx, chunk, len);
}

static bool method_from_httpd(int m, api_method_t *out)
{
    switch (m) {
    case HTTP_GET:    *out = API_GET;    return true;
    case HTTP_POST:   *out = API_POST;   return true;
    case HTTP_DELETE: *out = API_DELETE; return true;
    default:          return false;
    }
}

/**
 * Copy req->uri minus any query string.
 *
 * httpd matches routes on the pre-'?' portion but hands the handler the whole
 * URI, so `/api/state?x=1` must not be walked into the route table verbatim —
 * it would 404 where it has always worked.
 */
static bool request_path(const httpd_req_t *req, char *buf, size_t buf_size)
{
    const char *uri = req->uri;
    const char *q   = strchr(uri, '?');
    size_t len = (q != NULL) ? (size_t)(q - uri) : strlen(uri);
    if (len + 1 > buf_size) {
        return false;
    }
    memcpy(buf, uri, len);
    buf[len] = '\0';
    return true;
}

/* --------------------------------------------------------------------- *
 * The generic handler
 * --------------------------------------------------------------------- */

static esp_err_t api_http_handler(httpd_req_t *req)
{
    char path[128];
    if (!request_path(req, path, sizeof(path))) {
        return send_error(req, 404, API_ERR_NOT_FOUND);
    }

    api_method_t method;
    if (!method_from_httpd(req->method, &method)) {
        return send_error(req, 405, API_ERR_METHOD_NOT_ALLOWED);
    }

    bool path_known = false;
    const api_route_t *route =
        api_route_match(api_routes, api_route_count, method, path, &path_known);
    if (route == NULL) {
        /* Only reachable for a path under a wildcard pattern — e.g.
         * /api/presets/3/bogus, which the old single preset handler quietly
         * treated as a save of slot 3. */
        return send_error(req, path_known ? 405 : 404,
                          path_known ? API_ERR_METHOD_NOT_ALLOWED : API_ERR_NOT_FOUND);
    }

    /* --- cross-origin (CW-06) --------------------------------------- */
    if (method != API_GET) {
        /* A header too long for its buffer is refused, never treated as
         * absent: an attacker picks the length of their own origin. */
        char origin[160];
        char host[160];
        esp_err_t oerr = httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin));
        if (oerr != ESP_ERR_NOT_FOUND) {
            if (oerr != ESP_OK ||
                httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK ||
                !api_http_origin_allowed(method, origin, host)) {
                return send_error(req, 403, API_ERR_CROSS_ORIGIN);
            }
        }
    }

    /* --- body ------------------------------------------------------- */
    char   buf[API_HTTP_MAX_BODY];
    cJSON *body = NULL;
    int    len  = 0;

    if (route->max_body > 0) {
        const char *problem = api_route_check_body_len(route, req->content_len);
        if (problem != NULL) {
            return send_error(req, 400, problem);
        }

        len = req->content_len;
        if (len > 0) {
            if ((size_t)len >= sizeof(buf)) {
                /* Unreachable while every max_body is <= API_HTTP_MAX_BODY;
                 * kept so a future table edit fails loudly rather than
                 * overflowing this buffer. */
                ESP_LOGE(TAG, "%s declares max_body %u > %d",
                         route->path, (unsigned)route->max_body, API_HTTP_MAX_BODY);
                return send_error(req, 500, "Route body limit exceeds buffer");
            }
            int total = 0;
            while (total < len) {
                int ret = httpd_req_recv(req, buf + total, len - total);
                if (ret <= 0) {
                    if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                        httpd_resp_send_408(req);
                    }
                    return ESP_FAIL;
                }
                total += ret;
            }
            buf[total] = '\0';
        }

        const char *err = NULL;
        int rc = api_route_parse_body(route, len > 0 ? buf : NULL, len, &body, &err);
        if (rc != 0) {
            return send_error(req, rc, err);
        }
    }

    /* --- dispatch --------------------------------------------------- */
    api_out_t out;
    int status = api_core_invoke(route, path, body, &out);
    cJSON_Delete(body);

    /* --- respond ---------------------------------------------------- */
    esp_err_t sent;

    /* A failing status usually means an error envelope — but not always:
     * POST /api/update/install answers 409 with the full status document, and
     * that body is passed through with its status untouched. */
    if (status >= 400 && out.json == NULL) {
        sent = send_error(req, status, out.err);
    } else if (out.text_stream != NULL) {
        httpd_resp_set_status(req, status_line(status));
        httpd_resp_set_type(req, "text/plain");
        out.text_stream(text_chunk_sink, req);
        httpd_resp_send_chunk(req, NULL, 0);
        sent = ESP_OK;
    } else if (out.blob_stream != NULL) {
        /* BUG-26: a binary body, offered as a download. The same chunk sink
         * as text — bytes are bytes to httpd — with the headers a browser
         * needs to save it under a useful name instead of rendering it. */
        char disposition[80];
        snprintf(disposition, sizeof(disposition),
                 "attachment; filename=\"%s\"",
                 out.blob_name ? out.blob_name : "blob.bin");
        httpd_resp_set_status(req, status_line(status));
        httpd_resp_set_type(req, "application/octet-stream");
        httpd_resp_set_hdr(req, "Content-Disposition", disposition);
        out.blob_stream(text_chunk_sink, req);
        httpd_resp_send_chunk(req, NULL, 0);
        sent = ESP_OK;
    } else {
        char *json = (out.json != NULL) ? cJSON_PrintUnformatted(out.json) : NULL;
        cJSON_Delete(out.json);
        if (json == NULL) {
            /* Heap pressure — a status poll mid-TLS-download is the likely
             * moment. A NULL here must be a 500, not a strlen(NULL) panic. */
            sent = send_error(req, 500, "Out of memory");
        } else {
            httpd_resp_set_status(req, status_line(status));
            httpd_resp_set_type(req, "application/json");
            httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
            free(json);
            sent = ESP_OK;
        }
    }

    /* Reboot and factory reset: the response is on the wire before the device
     * goes away. These do not return. */
    if (out.after_send != NULL) {
        out.after_send();
    }

    return sent;
}

/* --------------------------------------------------------------------- *
 * Registration
 * --------------------------------------------------------------------- */

/** JSON 405 for a path httpd itself rejected, so both transports agree. */
static esp_err_t method_not_allowed(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    return send_error(req, 405, API_ERR_METHOD_NOT_ALLOWED);
}

esp_err_t api_http_register(httpd_handle_t server)
{
    unsigned registered = 0;

    for (size_t i = 0; i < api_route_count; i++) {
        char pattern[96];
        if (!api_route_http_pattern(&api_routes[i], pattern, sizeof(pattern))) {
            ESP_LOGE(TAG, "Route pattern too long: %s", api_routes[i].path);
            return ESP_ERR_INVALID_SIZE;
        }

        /* Two routes can share one httpd pattern: `/api/presets/:slot` and
         * `/api/presets/:slot/activate` both collapse to the preset wildcard.
         * httpd refuses a duplicate registration, so register each distinct
         * (method, pattern) once and let api_route_match() do the rest. */
        bool already = false;
        for (size_t j = 0; j < i && !already; j++) {
            char earlier[96];
            if (api_routes[j].method == api_routes[i].method &&
                api_route_http_pattern(&api_routes[j], earlier, sizeof(earlier)) &&
                strcmp(earlier, pattern) == 0) {
                already = true;
            }
        }
        if (already) {
            continue;
        }

        /* httpd_register_uri_handler() copies the struct but keeps the `uri`
         * POINTER, so the string has to outlive this loop. A route without a
         * placeholder can hand over its own .rodata literal; only a wildcard
         * pattern is a fresh string, and those get a one-off strdup that
         * lives as long as the server does (today: exactly one, the preset
         * wildcard). */
        const char *uri_str;
        if (strcmp(pattern, api_routes[i].path) == 0) {
            uri_str = api_routes[i].path;
        } else {
            uri_str = strdup(pattern);
            if (uri_str == NULL) {
                ESP_LOGE(TAG, "Out of memory registering %s", pattern);
                return ESP_ERR_NO_MEM;
            }
        }

        httpd_method_t m = (api_routes[i].method == API_GET)  ? HTTP_GET
                         : (api_routes[i].method == API_POST) ? HTTP_POST
                                                              : HTTP_DELETE;
        httpd_uri_t uri = {
            .uri      = uri_str,
            .method   = m,
            .handler  = api_http_handler,
            .user_ctx = NULL,
        };
        esp_err_t err = httpd_register_uri_handler(server, &uri);
        if (err != ESP_OK) {
            char eb[LAMP_ERR_STR_LEN];
            ESP_LOGE(TAG, "Failed to register %s %s: %s",
                     api_method_name(api_routes[i].method), pattern,
                     lamp_err_str(err, eb, sizeof(eb)));
            return err;
        }
        registered++;
    }

    httpd_register_err_handler(server, HTTPD_405_METHOD_NOT_ALLOWED, method_not_allowed);

    ESP_LOGI(TAG, "API registered (%u routes, %u httpd handlers)",
             (unsigned)api_route_count, registered);
    return ESP_OK;
}
