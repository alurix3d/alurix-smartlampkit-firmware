// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Customer-facing error strings (BUG-343)
 *
 * See lamp_err_str.h. The table below is deliberately short: every entry is
 * a code one of the update / manifest / download / preset / boot-validation
 * paths can actually hand to a customer surface. Adding a code costs the
 * string plus 8 bytes; adding IDF's whole table costs ~8 KiB.
 *
 * Code values are IDF 5.x (esp_err.h, esp_http_client.h, esp_tls_errors.h,
 * esp_ota_ops.h, nvs.h, esp_wifi.h, esp_image_format.h) written as literals
 * so this file has no component-header dependency and the host test compiles
 * it verbatim. The bases are stable across IDF 5.x; the per-domain offsets
 * are checked against the real headers below where they are available.
 */

#include "lamp_err_str.h"

#include <stdio.h>

/* Domain bases (IDF 5.x). */
#define ERR_HTTP_BASE   0x7000
#define ERR_TLS_BASE    0x8000
#define ERR_OTA_BASE    0x1500
#define ERR_NVS_BASE    0x1100
#define ERR_WIFI_BASE   0x3000
#define ERR_IMAGE_BASE  0x2000

#ifdef ESP_ERR_HTTP_BASE
_Static_assert(ESP_ERR_HTTP_BASE == ERR_HTTP_BASE, "IDF HTTP error base moved");
#endif
#ifdef ESP_ERR_OTA_BASE
_Static_assert(ESP_ERR_OTA_BASE == ERR_OTA_BASE, "IDF OTA error base moved");
#endif
#ifdef ESP_ERR_NVS_BASE
_Static_assert(ESP_ERR_NVS_BASE == ERR_NVS_BASE, "IDF NVS error base moved");
#endif

typedef struct {
    esp_err_t   code;
    const char *text;
} err_name_t;

static const err_name_t k_names[] = {
    /* esp_err.h generic codes (ESP_OK is special-cased in lamp_err_str) */
    { -1,    "failed" },
    { 0x101, "out of memory" },
    { 0x102, "invalid argument" },
    { 0x103, "invalid state" },
    { 0x104, "invalid size" },
    { 0x105, "not found" },
    { 0x106, "not supported" },
    { 0x107, "timeout" },
    { 0x108, "invalid response" },
    { 0x109, "bad checksum" },
    { 0x10A, "invalid version" },
    { 0x10D, "not allowed" },

    /* esp_http_client.h (ERR_HTTP_BASE + n; +100..+599 are "HTTP N") */
    { ERR_HTTP_BASE + 1,  "too many redirects" },
    { ERR_HTTP_BASE + 2,  "connect failed" },
    { ERR_HTTP_BASE + 3,  "send failed" },
    { ERR_HTTP_BASE + 4,  "no response headers" },
    { ERR_HTTP_BASE + 5,  "unsupported URL scheme" },
    { ERR_HTTP_BASE + 6,  "not connected" },
    { ERR_HTTP_BASE + 8,  "connection closed" },
    { ERR_HTTP_BASE + 11, "read timeout" },
    { ERR_HTTP_BASE + 12, "incomplete response" },

    /* esp_tls_errors.h */
    { ERR_TLS_BASE + 0x01, "DNS lookup failed" },
    { ERR_TLS_BASE + 0x02, "cannot create socket" },
    { ERR_TLS_BASE + 0x04, "cannot connect to server" },
    { ERR_TLS_BASE + 0x06, "connect timeout" },
    { ERR_TLS_BASE + 0x08, "connection closed by server" },
    { ERR_TLS_BASE + 0x09, "TLS handshake timeout" },
    { ERR_TLS_BASE + 0x15, "certificate parse failed" },
    { ERR_TLS_BASE + 0x1A, "TLS handshake failed" },
    { ERR_TLS_BASE + 0x1D, "TLS read failed" },

    /* esp_ota_ops.h */
    { ERR_OTA_BASE + 0x01, "OTA slot is the running partition" },
    { ERR_OTA_BASE + 0x02, "OTA boot data invalid" },
    { ERR_OTA_BASE + 0x03, "firmware image invalid" },
    { ERR_OTA_BASE + 0x04, "firmware security version too old" },
    { ERR_OTA_BASE + 0x05, "rollback not possible" },
    { ERR_OTA_BASE + 0x06, "running image not yet validated" },

    /* esp_image_format.h */
    { ERR_IMAGE_BASE + 1, "flash read failed" },
    { ERR_IMAGE_BASE + 2, "image header invalid" },

    /* nvs.h */
    { ERR_NVS_BASE + 0x01, "storage not initialized" },
    { ERR_NVS_BASE + 0x02, "setting not found" },
    { ERR_NVS_BASE + 0x04, "storage read-only" },
    { ERR_NVS_BASE + 0x05, "storage full" },
    { ERR_NVS_BASE + 0x06, "bad setting name" },
    { ERR_NVS_BASE + 0x0e, "setting too long" },

    /* esp_wifi.h */
    { ERR_WIFI_BASE + 1,  "Wi-Fi not initialized" },
    { ERR_WIFI_BASE + 2,  "Wi-Fi not started" },
    { ERR_WIFI_BASE + 7,  "Wi-Fi connection error" },
    { ERR_WIFI_BASE + 10, "bad SSID" },
    { ERR_WIFI_BASE + 11, "bad Wi-Fi password" },
    { ERR_WIFI_BASE + 12, "Wi-Fi timeout" },
    { ERR_WIFI_BASE + 15, "Wi-Fi not connected" },
};

const char *lamp_err_str(esp_err_t err, char *buf, size_t len)
{
    if (buf == NULL || len == 0) {
        return "?";
    }

    if (err == ESP_OK) {
        snprintf(buf, len, "ok");
        return buf;
    }

    /* The manifest fetch folds a non-200 reply into ERR_HTTP_BASE + status
     * (lamp_fw_manifest.c). Only real HTTP status numbers map this way; the
     * client's own codes (+1..+12) are named in the table above. The status
     * number IS the name, so no code suffix. */
    if (err >= ERR_HTTP_BASE + 100 && err <= ERR_HTTP_BASE + 599) {
        snprintf(buf, len, "HTTP %d", (int)(err - ERR_HTTP_BASE));
        return buf;
    }

    /* BUG-359: a named code still carries its number. The name is a courtesy
     * for the common cases; the number is what a technical reader looks up,
     * and what a report must contain when the name is too generic to act on.
     * ESP_FAIL is the one negative code and reads better in decimal. */
    for (size_t i = 0; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (k_names[i].code == err) {
            if (err < 0) {
                snprintf(buf, len, "%s (%d)", k_names[i].text, (int)err);
            } else {
                snprintf(buf, len, "%s (0x%x)", k_names[i].text, (unsigned)err);
            }
            return buf;
        }
    }

    /* Never a category word: a hex code can be looked up later. */
    snprintf(buf, len, "0x%x", (unsigned)err);
    return buf;
}
