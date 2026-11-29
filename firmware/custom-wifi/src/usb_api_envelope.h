// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — USB Serial API wire envelope (BUG-157)
 *
 * The only thing USB adds to the API: a line-framing envelope. Everything
 * inside it — path, method, body, status, error message — is what HTTP
 * carries, unchanged (REQ §11.1).
 *
 *   request   {"id": 1, "method": "POST", "path": "/api/state",
 *              "body": {"brightness": 128}}
 *   response  {"id": 1, "status": 200, "body": { ...what HTTP returns... }}
 *   error     {"id": 1, "status": 400, "error": "Invalid JSON"}
 *
 * Pure cJSON, no ESP-IDF: the framing rules are provable on the host
 * (test_usb_api_envelope.c), which is where the byte-exactness this file
 * promises is actually checked.
 */

#pragma once

#include "api_route_match.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Why a line was not a usable request. */
typedef enum {
    USB_ENV_OK = 0,
    USB_ENV_NOT_JSON,
    USB_ENV_NOT_OBJECT,
    USB_ENV_BAD_METHOD,
    USB_ENV_BAD_PATH,
    USB_ENV_SUBSCRIBE,   /* not an error: an event subscription (BUG-318) */
} usb_env_result_t;

/**
 * A parsed request. Every pointer borrows from `root`, which the caller owns
 * and must cJSON_Delete() once the response has been built.
 */
typedef struct {
    cJSON       *root;    /* the parsed line; non-NULL unless USB_ENV_NOT_JSON */
    cJSON       *id;      /* echo id: a number or string, else NULL          */
    api_method_t method;
    const char  *path;
    cJSON       *body;    /* NULL when absent                                */
    cJSON       *subscribe; /* set with USB_ENV_SUBSCRIBE: the requested list */
} usb_api_request_t;

/**
 * Parse one NDJSON line.
 *
 * On any result other than USB_ENV_NOT_JSON, `out->root` is set and `out->id`
 * is filled if the line got that far — an envelope error still echoes the id
 * when the sender supplied a usable one. Unknown keys are ignored.
 *
 * A line carrying a `subscribe` key is an event subscription, not a route
 * request (usb_api_events.h): it returns USB_ENV_SUBSCRIBE with `subscribe`
 * set, whatever else the line holds, and `method`/`path` are not required.
 *
 * `body` is passed through whatever its JSON type: HTTP has always accepted a
 * non-object body and simply found none of its fields, and "the same API on
 * both transports" means USB does too.
 */
usb_env_result_t usb_api_envelope_parse(const char *line, usb_api_request_t *out);

/** The `error` string for a parse result, e.g. "Invalid envelope: not JSON". */
const char *usb_api_envelope_reason(usb_env_result_t result);

/**
 * Serialise a response frame, newline-terminated. Caller free()s the result;
 * NULL on allocation failure.
 *
 * Takes ownership of `body` (which may be NULL — the key is then omitted).
 */
char *usb_api_envelope_response(const cJSON *id, int status, cJSON *body);

/** Serialise an error frame, newline-terminated. Caller free()s. */
char *usb_api_envelope_error(const cJSON *id, int status, const char *message);

/**
 * The opening of a text-route frame, up to and including the quote that
 * starts the body string: `{"id":1,"status":200,"body":"`.
 *
 * GET /api/log can be tens of kilobytes, so it is written as an escaped JSON
 * string in chunks rather than built in memory first. The closing `"}\n` is
 * USB_API_TEXT_SUFFIX. Caller free()s.
 */
char *usb_api_envelope_text_prefix(const cJSON *id, int status);

#define USB_API_TEXT_SUFFIX "\"}\n"

/**
 * Escape `len` bytes as JSON string content (no surrounding quotes) and hand
 * the result to `write` in chunks.
 */
void usb_api_json_escape(const char *src, size_t len,
                         api_text_write_fn write, void *ctx);

#ifdef __cplusplus
}
#endif
