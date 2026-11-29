// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Transport-neutral API core (BUG-157)
 *
 * One route table, one dispatch path, two transports. HTTP (api_http.c) and
 * USB Serial (usb_api.c) both resolve a request through api_routes[] and call
 * the same core function; neither owns an endpoint the other lacks, which is
 * what makes "the same API on both transports" structural rather than
 * aspirational. test_api_doc_contract.py asserts this table and the summary
 * table in the user-facing API reference are the same set.
 *
 * A core function is `int fn(const char *path, const cJSON *body, api_out_t *out)`
 * — see api_route_match.h. It returns the HTTP status code, and every status
 * code and error message string is the one the httpd-typed handler produced
 * before the refactor.
 */

#pragma once

#include "api_route_match.h"

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Every API endpoint, on both transports. Defined in api_core.c. */
extern const api_route_t api_routes[];
extern const size_t api_route_count;

/**
 * Create the API mutex. Call once, before either transport starts.
 *
 * Until BUG-157 every handler ran on the single httpd task, so the core had no
 * concurrency to speak of; effects_engine.c still has no mutex of its own. A
 * serial caller adds a second one, so all core calls are serialised here. (The
 * pre-existing httpd-vs-render race inside effects_engine.c is a separate
 * problem and is unchanged.)
 */
esp_err_t api_core_init(void);

/**
 * Run a matched route's core function under the API mutex.
 *
 * `*out` is zeroed first, so a core function only sets what it produces.
 * Returns the HTTP status code. On >= 400, `out->err` carries the message.
 *
 * Anything the response implies but must happen *after* it is flushed — the
 * reboot and factory-reset routes — arrives as `out->after_send`, which the
 * transport calls once the bytes are on the wire.
 */
int api_core_invoke(const api_route_t *route, const char *path,
                    const cJSON *body, api_out_t *out);

#ifdef __cplusplus
}
#endif
