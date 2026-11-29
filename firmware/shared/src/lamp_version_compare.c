// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Firmware Version Compare (BUG-11, D1.2)
 *
 * See lamp_version_compare.h for the contract. Pure C, no ESP-IDF
 * dependencies; host-tested in firmware/tests/host/test_version_compare.c.
 */

#include "lamp_version_compare.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/** Parse a non-negative decimal field that must start with a digit. */
static bool parse_field(const char **p, int *out)
{
    if (!isdigit((unsigned char)**p)) return false;
    char *end = NULL;
    long v = strtol(*p, &end, 10);
    if (end == *p || v < 0 || v > 0x7FFFFFF) return false;
    *p = end;
    *out = (int)v;
    return true;
}

bool lamp_version_parse(const char *s, lamp_semver_t *out)
{
    if (s == NULL || out == NULL) return false;

    const char *p = s;

    /* Optional "smartlamp-<name>-" tag prefix (D1.2: strip the prefix). */
    static const char TAG_PREFIX[] = "smartlamp-";
    if (strncmp(p, TAG_PREFIX, sizeof(TAG_PREFIX) - 1) == 0) {
        const char *dash = strchr(p + sizeof(TAG_PREFIX) - 1, '-');
        if (dash == NULL) return false;
        p = dash + 1;
    }

    /* Optional leading "v". */
    if (*p == 'v' || *p == 'V') p++;

    lamp_semver_t v;
    if (!parse_field(&p, &v.major)) return false;
    if (*p != '.') return false;
    p++;
    if (!parse_field(&p, &v.minor)) return false;
    if (*p != '.') return false;
    p++;
    if (!parse_field(&p, &v.patch)) return false;

    /* Allowed suffixes: "", "-dirty", "-N-g<hex>", "-N-g<hex>-dirty".
     * A dev build compares as its base version (D1.2). Anything else
     * (pre-release identifiers, trailing junk) fails the parse. */
    if (*p == '\0') goto accept;
    if (*p != '-') return false;
    p++;

    if (strcmp(p, "dirty") == 0) goto accept;

    /* "-N-g<hex>" */
    if (!isdigit((unsigned char)*p)) return false;
    while (isdigit((unsigned char)*p)) p++;
    if (p[0] != '-' || p[1] != 'g') return false;
    p += 2;
    if (!isxdigit((unsigned char)*p)) return false;
    while (isxdigit((unsigned char)*p)) p++;
    if (*p == '\0') goto accept;
    if (strcmp(p, "-dirty") == 0) goto accept;
    return false;

accept:
    *out = v;
    return true;
}

int lamp_semver_cmp(const lamp_semver_t *a, const lamp_semver_t *b)
{
    if (a->major != b->major) return (a->major < b->major) ? -1 : 1;
    if (a->minor != b->minor) return (a->minor < b->minor) ? -1 : 1;
    if (a->patch != b->patch) return (a->patch < b->patch) ? -1 : 1;
    return 0;
}

bool lamp_version_is_newer(const char *candidate, const char *current)
{
    lamp_semver_t c, r;
    if (!lamp_version_parse(candidate, &c)) return false;   /* fail closed */
    if (!lamp_version_parse(current, &r)) return false;     /* fail closed */
    return lamp_semver_cmp(&c, &r) > 0;
}
