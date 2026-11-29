// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — API route table types and matching (BUG-157)
 *
 * The transport-neutral half of the API: what a route *is*, and how a
 * (method, path) pair is resolved to one. Deliberately free of ESP-IDF and
 * FreeRTOS so the matching rules are provable on the host
 * (test_api_routes.c) — the same reasoning that keeps event_log_cmds.c
 * dependency-light.
 *
 * The table itself, and the core functions it points at, live in api_core.c.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/** The three methods the API uses. HTTP and USB both map onto these. */
typedef enum {
    API_GET = 0,
    API_POST,
    API_DELETE,
    API_METHOD_COUNT,
} api_method_t;

/** Writer a transport supplies for text routes — same shape as event_log_sink_fn. */
typedef void (*api_text_write_fn)(void *ctx, const char *chunk, size_t len);

/** A text route hands back one of these instead of a cJSON body. */
typedef void (*api_text_stream_fn)(api_text_write_fn write, void *ctx);

/**
 * A blob route (BUG-26) streams raw bytes the same way a text route streams
 * characters — same writer, same shape — but the transport renders it as
 * application/octet-stream with an attachment filename instead of text/plain.
 * Only HTTP can carry it: the USB envelope frames every response as one
 * JSON line, and a binary image has no place in it, so a blob route is
 * always API_RT_HTTP_ONLY as well (api_route_transport_refusal()).
 */
typedef void (*api_blob_stream_fn)(api_text_write_fn write, void *ctx);

/**
 * What a core function produces.
 *
 * On success exactly one of `json` / `text_stream` / `blob_stream` is set;
 * on failure (status >= 400) `err` carries the message. Every message is a string literal — the
 * same literal the httpd-typed handler used before the refactor — so this is a
 * borrowed pointer, never freed.
 *
 * `json` ownership passes to the transport, which serialises and deletes it.
 */
typedef struct {
    cJSON             *json;
    api_text_stream_fn text_stream;
    /** BUG-26: binary body, with the filename the HTTP transport attaches. */
    api_blob_stream_fn blob_stream;
    const char        *blob_name;
    const char        *err;
    /** Fires once the response has been written and flushed (reboot routes). */
    void (*after_send)(void);
} api_out_t;

/**
 * A core function: JSON in, JSON out, returning the HTTP status code.
 *
 * `path` is the concrete request path with any query string already stripped
 * (routes with a `:slot` placeholder parse it out themselves). `body` is NULL
 * when the request carried none.
 */
typedef int (*api_fn_t)(const char *path, const cJSON *body, api_out_t *out);

/** Empty or oversize body → 400 "Payload too large or empty" (read_post_body's contract). */
#define API_RT_BODY_REQUIRED (1u << 0)
/** Response is text/plain, streamed — not JSON. */
#define API_RT_TEXT          (1u << 1)
/** Present only in CONFIG_SMARTLAMP_TEST_API builds. */
#define API_RT_TEST_API      (1u << 2)
/** Response must be flushed before out->after_send fires. */
#define API_RT_REBOOTS       (1u << 3)
/** BUG-26: response is application/octet-stream, streamed via out->blob_stream. */
#define API_RT_BLOB          (1u << 4)
/** BUG-26: served over HTTP only — the USB transport answers 405 "HTTP only". */
#define API_RT_HTTP_ONLY     (1u << 5)

typedef struct {
    api_method_t method;
    /** Exact path, or one carrying a single ":slot" placeholder segment. */
    const char  *path;
    api_fn_t     fn;
    /** Maximum body bytes this route accepts. 0 = the route reads no body. */
    uint16_t     max_body;
    uint8_t      flags;
} api_route_t;

/**
 * Resolve a (method, path) pair against a table.
 *
 * Returns the matching route, or NULL. `path_known` (optional) distinguishes
 * the two failure modes a transport must report differently: a path no route
 * declares is 404, a path declared only for other methods is 405.
 */
const api_route_t *api_route_match(const api_route_t *table, size_t count,
                                   api_method_t method, const char *path,
                                   bool *path_known);

/**
 * Derive the httpd URI pattern for a route: the first ":" segment and
 * everything after it collapse to "*", which is what esp_http_server's
 * wildcard matcher understands. `/api/presets/:slot` and
 * `/api/presets/:slot/activate` therefore produce the same pattern and
 * register once — the fine-grained match happens in api_route_match().
 *
 * Returns false if `buf` is too small.
 */
bool api_route_http_pattern(const api_route_t *route, char *buf, size_t buf_size);

/* ---------------------------------------------------------------------
 * Body policy
 *
 * Shared so the two transports cannot answer an oversize or missing body
 * differently. The two oversize messages are not a style choice: they are the
 * two literals that already existed — read_post_body() in api_handlers.c said
 * "Payload too large or empty", read_body() in api_update.c and the inline
 * reader in web_server.c said "Payload too large" — and the route flag picks
 * between them so no message string changed in the refactor.
 * --------------------------------------------------------------------- */

/** Error strings both transports emit verbatim. */
#define API_ERR_NOT_FOUND          "Not found"
#define API_ERR_METHOD_NOT_ALLOWED "Method not allowed"
#define API_ERR_INVALID_JSON       "Invalid JSON"
#define API_ERR_BODY_TOO_LARGE     "Payload too large"
#define API_ERR_BODY_MISSING       "Payload too large or empty"
/** BUG-347: the 409 body for a reboot-class route refused mid-download. */
#define API_ERR_UPDATE_IN_PROGRESS "Firmware update in progress."
/** BUG-26: the 405 body a transport that cannot carry the route sends. */
#define API_ERR_HTTP_ONLY          "HTTP only"
/** CW-06: the 403 body for a cross-origin POST/DELETE over HTTP. */
#define API_ERR_CROSS_ORIGIN       "Cross-origin request forbidden"

/**
 * BUG-347: decide whether a route must be refused because a firmware
 * download is running. Every route that reboots the device — /api/reboot,
 * /api/factory_reset, /api/wifi/connect — carries API_RT_REBOOTS; a reboot
 * mid-download abandons the transfer (the beta tester who opened BUG-347
 * did exactly that, 4.7 s into a healthy 10 s download). Decided
 * server-side so both transports refuse identically; the UI mirrors it by
 * disabling the buttons and offering Cancel Update instead.
 *
 * Returns the 409 message to send, or NULL when the route may proceed.
 */
const char *api_route_reboot_refusal(const api_route_t *route,
                                     bool download_in_progress);

/**
 * BUG-26: decide whether a route may be served on this transport. A route
 * flagged API_RT_HTTP_ONLY — and any API_RT_BLOB route, whether or not the
 * table remembered to say so — is refused on a non-HTTP transport with a
 * 405, because a binary image cannot travel inside the USB line envelope.
 *
 * Returns the 405 message to send, or NULL when the route may proceed.
 */
const char *api_route_transport_refusal(const api_route_t *route, bool over_http);

/**
 * Check a body length against a route's policy without reading it — HTTP knows
 * Content-Length up front and rejects before receiving.
 *
 * Returns NULL when the length is acceptable, or the 400 message to send.
 */
const char *api_route_check_body_len(const api_route_t *route, int len);

/**
 * Apply a route's body policy and parse. `len <= 0` means the request carried
 * no body.
 *
 * Returns 0 with `*out_json` set (possibly NULL, for an absent optional body),
 * or 400 with `*err` set. Any JSON value is accepted, not just an object —
 * that is what the HTTP handlers have always done, and a route that is handed
 * an array simply finds none of its fields.
 *
 * The caller owns `*out_json` and must cJSON_Delete() it.
 */
int api_route_parse_body(const api_route_t *route, const char *raw, int len,
                         cJSON **out_json, const char **err);

/**
 * CW-06: may this HTTP request change state, judged by where it came from?
 *
 * A web page on any other site can make the user's browser send a POST or
 * DELETE to the lamp without asking (a no-cors fetch, a form post). The lamp
 * grants no CORS, so the page cannot read the answer, but the request still
 * runs: factory reset, Wi-Fi repoint, reboot. Every current browser labels
 * such a request with an Origin header, so a POST/DELETE whose Origin is
 * present and is not the Host it was sent to is refused.
 *
 * GET is always allowed, and so is a request with no Origin at all: curl,
 * scripts and the device suites send none. Content-Type is deliberately not
 * checked: bodyless routes (reboot, preset activate/delete) and untyped Blob
 * bodies carry none, so a Content-Type rule cannot stand alone, and it would
 * refuse host clients that label their JSON text/plain.
 *
 * HTTP only: the USB transport has no browser behind it.
 */
bool api_http_origin_allowed(api_method_t method, const char *origin,
                             const char *host);

/** Method name as it appears on the wire ("GET"), or NULL if out of range. */
const char *api_method_name(api_method_t method);

/** Parse an uppercase wire method name. Returns false if unrecognised. */
bool api_method_parse(const char *name, api_method_t *out);

#ifdef __cplusplus
}
#endif
