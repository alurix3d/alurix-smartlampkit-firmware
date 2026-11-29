// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Firmware Version Compare (BUG-11, D1.2)
 *
 * Pure semver comparison for the OTA "strictly newer" gate
 * (docs/ota-architecture.md §2, D1.2):
 *
 *   - Manifests carry a bare semver string ("1.3.0").
 *   - A device's compiled version may carry a "smartlamp-<fw>-" tag
 *     prefix, a leading "v", and a git-describe dev suffix
 *     ("-N-g<hash>[-dirty]"). All are stripped; a dev build between
 *     tags compares as its base version.
 *   - Comparison is numeric, field by field, on the X.Y.Z triple.
 *   - Anything that does not reduce to X.Y.Z fails to parse, and
 *     lamp_version_is_newer() fails CLOSED: an unparseable version on
 *     either side means "not newer" — no update is ever offered on
 *     garbage input.
 *
 * Pure functions, no ESP-IDF dependencies — host-tested in
 * firmware/tests/host/test_version_compare.c.
 */

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int major;
    int minor;
    int patch;
} lamp_semver_t;

/**
 * Parse a version string into its X.Y.Z triple.
 *
 * Accepted shapes (D1.2):
 *   "1.2.3"                                bare semver (manifest form)
 *   "v1.2.3"                               leading v (compiled form)
 *   "smartlamp-wifi-v1.2.3"                full tag form
 *   "v1.2.3-5-gabc123"                     dev build (compares as base)
 *   "v1.2.3-5-gabc123-dirty"               dirty dev build
 *   "v1.2.3-dirty"                         dirty on-tag build
 *
 * Anything else — "unknown", empty, negative fields, pre-release
 * identifiers ("1.2.3-rc1"), truncated triples — is rejected.
 *
 * @return true and *out filled on success; false otherwise (out untouched)
 */
bool lamp_version_parse(const char *s, lamp_semver_t *out);

/**
 * Compare two parsed versions numerically, field by field.
 * @return <0 if a<b, 0 if equal, >0 if a>b
 */
int lamp_semver_cmp(const lamp_semver_t *a, const lamp_semver_t *b);

/**
 * The D1.2 update gate: true only when BOTH strings parse AND
 * candidate is strictly greater than current. Fails closed.
 */
bool lamp_version_is_newer(const char *candidate, const char *current);

#ifdef __cplusplus
}
#endif
