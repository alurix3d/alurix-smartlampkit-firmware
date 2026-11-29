// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Same-Origin Check for State-Changing HTTP Requests
 *
 * A web page on any other site can make the user's browser send a POST to a
 * lamp without asking (a no-cors fetch, a form post). The lamp grants no CORS,
 * so the page cannot read the answer, but the request still runs. Every
 * current browser labels such a request with an Origin header, so a request
 * whose Origin is present and is not the Host it was sent to is refused.
 *
 * The setup portal applies this to every POST route (SP-06); it is the same
 * rule custom-wifi applies to POST and DELETE (CW-06), so the two firmwares
 * agree on what a cross-origin request is. GET is never checked. Content-Type
 * is deliberately not checked: bodyless routes carry none, and host clients
 * may label JSON text/plain.
 *
 * Pure string logic, host-tested in firmware/tests/host/test_http_origin.c.
 */

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief May a state-changing request with these headers run?
 *
 * @param origin The Origin header value, or NULL when the request had none.
 *               Absent or blank passes: curl, scripts and the device suites
 *               send none.
 * @param host   The Host header value, or NULL when absent.
 * @return true when Origin is absent/blank, or is http(s)://<host> with the
 *         authority (host and any port) equal to Host, case-insensitively.
 *         false for "null", any other scheme, another host or port, or an
 *         Origin with no Host to compare it against.
 */
bool lamp_http_origin_allowed(const char *origin, const char *host);

#ifdef __cplusplus
}
#endif
