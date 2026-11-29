// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Customer-facing error strings (BUG-343)
 *
 * custom-wifi and the setup portal build with CONFIG_ESP_ERR_TO_NAME_LOOKUP=n
 * (BUG-183 / BUG-10 size work), so esp_err_to_name() returns the literal
 * "UNKNOWN ERROR" for every code on those firmwares. And the composite
 * ESP_ERR_HTTP_BASE + <status> that the manifest fetch produces is not in
 * IDF's table even where the lookup is enabled. A beta tester's log therefore
 * read "Update check failed: UNKNOWN ERROR" for a cause nobody can recover.
 *
 * This helper is the fix chosen over re-enabling the IDF table (~8.3 KiB per
 * firmware, about 9 % of custom-wifi's headroom): it names only the codes the
 * OTA / manifest / TLS / NVS / Wi-Fi paths actually produce, renders
 * ESP_ERR_HTTP_BASE + N as "HTTP N", and falls back to the hex code — never a
 * category word, because "0x7002" can be looked up and "UNKNOWN ERROR" cannot.
 * BUG-359: a named code also carries its number — "not found (0x105)",
 * "failed (-1)" — so the log always holds the part that can be looked up.
 *
 * Pure: no logging, no allocation, no IDF component dependency (the code
 * values are the IDF 5.x constants written as literals so the module compiles
 * unchanged on the host — firmware/tests/host/test_err_str.c).
 */

#pragma once

#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Enough for the longest string the helper produces, plus NUL:
 *  "OTA slot is the running partition (0x1501)" is 42 characters. */
#define LAMP_ERR_STR_LEN 48

/**
 * Render an esp_err_t for a customer-visible surface.
 *
 * @param err  The code.
 * @param buf  Caller buffer; LAMP_ERR_STR_LEN bytes is always enough.
 * @param len  Size of @p buf. A short buffer truncates; len 0 or NULL buf
 *             returns a static "?" so the result is always printable.
 * @return @p buf (or the static fallback), NUL-terminated.
 */
const char *lamp_err_str(esp_err_t err, char *buf, size_t len);

#ifdef __cplusplus
}
#endif
