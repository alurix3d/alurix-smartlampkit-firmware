// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — API route matching (BUG-157)
 *
 * See api_route_match.h. Pure C: no ESP-IDF, no FreeRTOS, no allocation.
 */

#include "api_route_match.h"

#include <string.h>

static const char *const METHOD_NAMES[API_METHOD_COUNT] = {
    [API_GET]    = "GET",
    [API_POST]   = "POST",
    [API_DELETE] = "DELETE",
};

const char *api_method_name(api_method_t method)
{
    if ((int)method < 0 || (int)method >= API_METHOD_COUNT) {
        return NULL;
    }
    return METHOD_NAMES[method];
}

bool api_method_parse(const char *name, api_method_t *out)
{
    if (name == NULL) {
        return false;
    }
    for (int i = 0; i < API_METHOD_COUNT; i++) {
        if (strcmp(name, METHOD_NAMES[i]) == 0) {
            if (out != NULL) {
                *out = (api_method_t)i;
            }
            return true;
        }
    }
    return false;
}

/** Length of the path segment starting at `s` (up to '/' or end). */
static size_t segment_len(const char *s)
{
    const char *slash = strchr(s, '/');
    return (slash != NULL) ? (size_t)(slash - s) : strlen(s);
}

/**
 * Segment-wise match of a concrete path against a pattern.
 *
 * A ":name" pattern segment matches exactly one non-empty concrete segment —
 * so `/api/presets/:slot` matches `/api/presets/3` but NOT
 * `/api/presets/3/activate`, which is what keeps the two preset routes
 * distinct. Everything else compares literally.
 */
static bool path_matches(const char *pattern, const char *path)
{
    if (pattern == NULL || path == NULL) {
        return false;
    }

    while (*pattern != '\0' && *path != '\0') {
        if (*pattern != '/' || *path != '/') {
            /* Both must be sitting on a separator at each iteration; a
             * pattern and path that diverge in shape are not a match. */
            return false;
        }
        pattern++;
        path++;

        size_t pat_len  = segment_len(pattern);
        size_t path_len = segment_len(path);

        if (pat_len > 0 && pattern[0] == ':') {
            /* Placeholder: any single non-empty segment. */
            if (path_len == 0) {
                return false;
            }
        } else {
            if (pat_len != path_len || strncmp(pattern, path, pat_len) != 0) {
                return false;
            }
        }

        pattern += pat_len;
        path    += path_len;
    }

    return *pattern == '\0' && *path == '\0';
}

const api_route_t *api_route_match(const api_route_t *table, size_t count,
                                   api_method_t method, const char *path,
                                   bool *path_known)
{
    if (path_known != NULL) {
        *path_known = false;
    }
    if (table == NULL || path == NULL) {
        return NULL;
    }

    const api_route_t *found = NULL;
    for (size_t i = 0; i < count; i++) {
        if (!path_matches(table[i].path, path)) {
            continue;
        }
        if (path_known != NULL) {
            *path_known = true;
        }
        if (table[i].method == method) {
            found = &table[i];
            break;
        }
        /* Path is declared but for another method — keep looking; if
         * nothing matches, path_known turns this into a 405, not a 404. */
    }
    return found;
}

bool api_route_http_pattern(const api_route_t *route, char *buf, size_t buf_size)
{
    if (route == NULL || route->path == NULL || buf == NULL || buf_size == 0) {
        return false;
    }

    const char *colon = strchr(route->path, ':');
    if (colon == NULL) {
        size_t len = strlen(route->path);
        if (len + 1 > buf_size) {
            return false;
        }
        memcpy(buf, route->path, len + 1);
        return true;
    }

    /* Keep everything up to and including the separator before the
     * placeholder, then a single wildcard. */
    size_t prefix = (size_t)(colon - route->path);
    if (prefix + 2 > buf_size) {
        return false;
    }
    memcpy(buf, route->path, prefix);
    buf[prefix]     = '*';
    buf[prefix + 1] = '\0';
    return true;
}

/* --------------------------------------------------------------------- *
 * Reboot guard (BUG-347)
 * --------------------------------------------------------------------- */

const char *api_route_reboot_refusal(const api_route_t *route,
                                     bool download_in_progress)
{
    if (route == NULL || !download_in_progress) {
        return NULL;
    }
    return (route->flags & API_RT_REBOOTS) ? API_ERR_UPDATE_IN_PROGRESS : NULL;
}

/* --------------------------------------------------------------------- *
 * Transport guard (BUG-26)
 * --------------------------------------------------------------------- */

const char *api_route_transport_refusal(const api_route_t *route, bool over_http)
{
    if (route == NULL || over_http) {
        return NULL;
    }
    return (route->flags & (API_RT_HTTP_ONLY | API_RT_BLOB)) ? API_ERR_HTTP_ONLY
                                                            : NULL;
}

/* --------------------------------------------------------------------- *
 * Body policy
 * --------------------------------------------------------------------- */

const char *api_route_check_body_len(const api_route_t *route, int len)
{
    if (route == NULL || route->max_body == 0) {
        /* The route reads no body. Anything sent is ignored, exactly as httpd
         * discards a body no handler receives. */
        return NULL;
    }
    if (len < 0) {
        len = 0;
    }

    bool required = (route->flags & API_RT_BODY_REQUIRED) != 0;

    if (len == 0) {
        return required ? API_ERR_BODY_MISSING : NULL;
    }
    if ((unsigned)len >= route->max_body) {
        return required ? API_ERR_BODY_MISSING : API_ERR_BODY_TOO_LARGE;
    }
    return NULL;
}

int api_route_parse_body(const api_route_t *route, const char *raw, int len,
                         cJSON **out_json, const char **err)
{
    if (out_json != NULL) {
        *out_json = NULL;
    }

    const char *problem = api_route_check_body_len(route, len);
    if (problem != NULL) {
        if (err != NULL) {
            *err = problem;
        }
        return 400;
    }

    if (route == NULL || route->max_body == 0 || raw == NULL || len <= 0) {
        return 0;
    }

    cJSON *json = cJSON_Parse(raw);
    if (json == NULL) {
        if (err != NULL) {
            *err = API_ERR_INVALID_JSON;
        }
        return 400;
    }
    if (out_json != NULL) {
        *out_json = json;
    } else {
        cJSON_Delete(json);
    }
    return 0;
}

/* --------------------------------------------------------------------- *
 * HTTP cross-origin check (CW-06)
 * --------------------------------------------------------------------- */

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

bool api_http_origin_allowed(api_method_t method, const char *origin,
                             const char *host)
{
    if (method == API_GET || origin == NULL) {
        return true;
    }
    origin = skip_ws(origin);
    if (*origin == '\0') {
        /* Not a browser (curl, scripts, the device suites): nothing to check. */
        return true;
    }

    /* "null" (sandboxed frame, file: page, no-referrer policy) and any
     * non-http(s) scheme are never this lamp's own page. */
    const char *origin_host;
    if (strncmp(origin, "http://", 7) == 0) {
        origin_host = origin + 7;
    } else if (strncmp(origin, "https://", 8) == 0) {
        origin_host = origin + 8;
    } else {
        return false;
    }

    size_t origin_len = token_len(origin_host, '/');
    if (host == NULL) {
        return false;
    }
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
