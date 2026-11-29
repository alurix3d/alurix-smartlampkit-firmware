// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — request-body validation for the API handlers
 *
 * The checks api_handlers.c runs on a body before it changes any state:
 * colour arrays, sparse pixel lists, IPv4 strings, the static-IP
 * configuration as a whole, and the device-name byte limit. Free of ESP-IDF
 * and FreeRTOS (cJSON and the shared RGBW type only) so the rules are proved
 * on the host by test_api_validate.c; the handlers themselves drag in the
 * whole firmware and are only reachable on a device.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "rgbw_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Longest device name NVS round-trips: GET /api/config reads it into 33 bytes. */
#define API_DEVICE_NAME_MAX_BYTES 32

/**
 * Parse an `[r, g, b, w]` colour. All four elements must be JSON numbers;
 * each is clamped to 0..255 (a non-integer is truncated first). Returns
 * false, leaving *out untouched, for anything else.
 */
bool api_parse_rgbw(const cJSON *arr, rgbw_color_t *out);

/**
 * Check a sparse `/api/pixels` list — `[index, [r,g,b,w], index, ...]` —
 * without writing anything, so a bad pair rejects the whole request.
 * Returns NULL if every pair is valid, else the error message for the 400.
 */
const char *api_check_sparse_pixels(const cJSON *arr, int num_leds);

/**
 * True for a dotted-quad IPv4 address a static configuration can use:
 * four decimal octets 0..255, no leading zeros (lwIP would read "010" as
 * octal 8), and neither 0.0.0.0 nor 255.255.255.255 — lwIP's ipaddr_addr()
 * returns 255.255.255.255 for a string it cannot parse, and wifi_manager
 * treats both values as "not configured".
 */
bool api_is_valid_ipv4(const char *s);

/** The static-IP keys as currently stored in NVS ("" when unset). */
typedef struct {
    uint8_t     enabled;
    const char *ip;
    const char *netmask;
    const char *gateway;
} api_static_ip_t;

/**
 * Validate the static-IP fields of a POST /api/config body against what is
 * already stored. Any non-empty static_ip / netmask / gateway / dns string
 * must be a usable address; and if the body carries static_ip_enabled,
 * static_ip, netmask or gateway and static IP ends up enabled (from the body,
 * or already stored), static_ip, netmask and gateway — each taken from the
 * body when present, else from *stored — must all be usable. A body touching
 * none of those four is not checked against *stored.
 * Returns NULL if the body may be applied, else the error message for the 400.
 */
const char *api_check_static_ip(const cJSON *body, const api_static_ip_t *stored);

/**
 * Length in bytes of the longest prefix of `s` that is at most `max_bytes`
 * long and does not end inside a UTF-8 multi-byte sequence.
 */
size_t api_utf8_prefix_len(const char *s, size_t max_bytes);

/**
 * Whether a POST /api/state change goes to the persistent event log. Only
 * power and effect changes do: the web page streams brightness and color
 * many times a second while a finger moves, and logging each step would fill
 * the 16 KB log in minutes and push out the history support needs.
 */
bool api_state_change_is_logged(bool was_on, int was_effect, bool on, int effect);

#ifdef __cplusplus
}
#endif
