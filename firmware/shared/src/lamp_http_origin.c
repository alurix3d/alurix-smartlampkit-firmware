// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Same-Origin Check for State-Changing HTTP Requests
 *
 * See lamp_http_origin.h. Host-tested in firmware/tests/host/test_http_origin.c.
 */

#include "lamp_http_origin.h"

#include <stddef.h>
#include <string.h>

static int ascii_tolower(int c)
{
    return (c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c;
}

/* Length of the leading run of `s` that is not whitespace (or `stop`). */
static size_t token_len(const char *s, char stop)
{
    size_t n = 0;
    while (s[n] != '\0' && s[n] != ' ' && s[n] != '\t' && s[n] != stop) {
        n++;
    }
    return n;
}

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    return s;
}

bool lamp_http_origin_allowed(const char *origin, const char *host)
{
    if (origin == NULL) {
        return true;
    }
    origin = skip_ws(origin);
    if (*origin == '\0') {
        return true;
    }

    /* "null" (sandboxed frame, file: page, no-referrer policy) and any
     * non-http(s) scheme are never the lamp's own page. */
    const char *origin_host;
    if (strncmp(origin, "http://", 7) == 0) {
        origin_host = origin + 7;
    } else if (strncmp(origin, "https://", 8) == 0) {
        origin_host = origin + 8;
    } else {
        return false;
    }

    if (host == NULL) {
        return false;
    }
    size_t origin_len = token_len(origin_host, '/');
    host = skip_ws(host);
    size_t host_len = token_len(host, '\0');
    if (origin_len == 0 || origin_len != host_len) {
        return false;
    }
    for (size_t i = 0; i < origin_len; i++) {
        if (ascii_tolower((unsigned char)origin_host[i]) !=
            ascii_tolower((unsigned char)host[i])) {
            return false;
        }
    }
    return true;
}
