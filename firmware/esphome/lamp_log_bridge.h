// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — logger.on_message → event-log line cleaner (BUG-350)
 *
 * ESPHome's LoggerMessageTrigger hands the lambda the RENDERED log line:
 * ANSI colour codes plus the "[E][tag:123][task]: " prefix, e.g.
 *
 *   "\e[1;31m[E][http_request.update:098]\e[1;31m[update_task]\e[1;31m: Failed to fetch manifest from http://…\e[0m"
 *
 * Written as-is that wastes most of the event-log line on colour codes and a
 * prefix the event log already carries as its own [tag] — the first bench
 * dump after the bridge landed truncated the manifest URL to "ht". This
 * strips both and keeps the message body only.
 *
 * Plain C, no dependencies, so firmware/tests/host/test_lamp_log_bridge.c
 * compiles it unchanged.
 */

#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Copy `msg` into `out` (NUL-terminated, at most out_len - 1 chars) with:
 *   - every ESC '[' … final-byte sequence removed;
 *   - one leading run of "[…]" groups followed by ": " removed — the
 *     ESPHome level/tag/task prefix — when present.
 * Returns `out` (or "" for a NULL/empty input or a zero-length buffer).
 */
static inline const char *lamp_log_bridge_clean(const char *msg, char *out, size_t out_len)
{
    if (!out || out_len == 0) return "";
    out[0] = '\0';
    if (!msg) return out;

    /* Pass 1: strip ANSI escape sequences into out. */
    size_t n = 0;
    for (const char *p = msg; *p && n + 1 < out_len; p++) {
        if (*p == '\033' && p[1] == '[') {
            p += 2;
            while (*p && !((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z'))) p++;
            if (!*p) break;
            continue;               /* skip the final byte too */
        }
        out[n++] = *p;
    }
    out[n] = '\0';

    /* Pass 2: drop the "[X][tag:line][task]: " prefix, if the line starts with
     * a '[' group. Only a run of bracket groups immediately followed by ": "
     * counts — a message that merely begins with '[' is left alone. */
    if (out[0] == '[') {
        size_t i = 0;
        while (out[i] == '[') {
            size_t j = i + 1;
            while (out[j] && out[j] != ']') j++;
            if (out[j] != ']') { i = 0; break; }
            i = j + 1;
        }
        if (i > 0 && out[i] == ':' && out[i + 1] == ' ') {
            size_t start = i + 2;
            size_t k = 0;
            while (out[start + k]) { out[k] = out[start + k]; k++; }
            out[k] = '\0';
            n = k;
        }
    }

    /* Trim trailing whitespace the renderer may leave behind. */
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = '\0';
    return out;
}

#ifdef __cplusplus
}
#endif
