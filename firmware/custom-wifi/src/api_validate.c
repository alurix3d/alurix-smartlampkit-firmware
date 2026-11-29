// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — request-body validation for the API handlers
 *
 * See api_validate.h. Host-tested by firmware/tests/host/test_api_validate.c.
 */

#include "api_validate.h"

#include <string.h>

static int clamp_channel(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return v;
}

bool api_parse_rgbw(const cJSON *arr, rgbw_color_t *out)
{
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) != 4) {
        return false;
    }
    int ch[4];
    for (int i = 0; i < 4; i++) {
        const cJSON *it = cJSON_GetArrayItem(arr, i);
        if (!cJSON_IsNumber(it)) {
            return false;
        }
        /* cJSON saturates valueint to INT_MIN/INT_MAX for huge doubles. */
        ch[i] = clamp_channel(it->valueint);
    }
    out->r = (uint8_t)ch[0];
    out->g = (uint8_t)ch[1];
    out->b = (uint8_t)ch[2];
    out->w = (uint8_t)ch[3];
    return true;
}

const char *api_check_sparse_pixels(const cJSON *arr, int num_leds)
{
    int n = cJSON_GetArraySize(arr);
    if (n % 2 != 0) {
        return "Sparse format requires an even number of elements [index, color, ...]";
    }
    for (int i = 0; i < n; i += 2) {
        const cJSON *idx = cJSON_GetArrayItem(arr, i);
        if (!cJSON_IsNumber(idx)) {
            return "Sparse format: expected index (number)";
        }
        if (idx->valueint < 0 || idx->valueint >= num_leds) {
            return "Pixel index out of range";
        }
        rgbw_color_t c;
        if (!api_parse_rgbw(cJSON_GetArrayItem(arr, i + 1), &c)) {
            return "Invalid color format (expected [r,g,b,w])";
        }
    }
    return NULL;
}

bool api_is_valid_ipv4(const char *s)
{
    if (s == NULL) {
        return false;
    }
    unsigned octets[4];
    int n = 0;
    const char *p = s;
    while (n < 4) {
        if (*p < '0' || *p > '9') {
            return false;                       /* empty octet or junk */
        }
        if (p[0] == '0' && p[1] >= '0' && p[1] <= '9') {
            return false;                       /* leading zero: octal to lwIP */
        }
        unsigned v = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (unsigned)(*p - '0');
            if (++digits > 3 || v > 255) {
                return false;
            }
            p++;
        }
        octets[n++] = v;
        if (n < 4) {
            if (*p != '.') {
                return false;
            }
            p++;
        }
    }
    if (*p != '\0') {
        return false;
    }
    bool all_zero = true, all_ones = true;
    for (int i = 0; i < 4; i++) {
        all_zero = all_zero && octets[i] == 0;
        all_ones = all_ones && octets[i] == 255;
    }
    return !all_zero && !all_ones;
}

/* A body field that, if present, must be a usable address; "" means unset. */
static bool field_ok(const cJSON *it)
{
    if (!cJSON_IsString(it) || it->valuestring[0] == '\0') {
        return true;
    }
    return api_is_valid_ipv4(it->valuestring);
}

const char *api_check_static_ip(const cJSON *body, const api_static_ip_t *stored)
{
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(body, "static_ip_enabled");
    const cJSON *ip = cJSON_GetObjectItemCaseSensitive(body, "static_ip");
    const cJSON *nm = cJSON_GetObjectItemCaseSensitive(body, "netmask");
    const cJSON *gw = cJSON_GetObjectItemCaseSensitive(body, "gateway");
    const cJSON *dns = cJSON_GetObjectItemCaseSensitive(body, "dns");

    if (!field_ok(ip))  return "Invalid static_ip address";
    if (!field_ok(nm))  return "Invalid netmask address";
    if (!field_ok(gw))  return "Invalid gateway address";
    if (!field_ok(dns)) return "Invalid dns address";

    /* Only a body that touches the static-IP configuration is checked as a
     * whole. A lamp that already stores a bad one (saved before this check
     * existed) must still accept a device_name or thermal change. */
    if (!en && !ip && !nm && !gw) {
        return NULL;
    }

    /* Same decoding as the NVS write in api_core_post_config(). */
    uint8_t enabled = stored->enabled;
    if (cJSON_IsNumber(en) || cJSON_IsBool(en)) {
        enabled = (cJSON_IsTrue(en) || en->valueint == 1) ? 1 : 0;
    }
    if (enabled != 1) {
        return NULL;
    }
    const char *eff_ip = cJSON_IsString(ip) ? ip->valuestring : stored->ip;
    const char *eff_nm = cJSON_IsString(nm) ? nm->valuestring : stored->netmask;
    const char *eff_gw = cJSON_IsString(gw) ? gw->valuestring : stored->gateway;
    if (!api_is_valid_ipv4(eff_ip) || !api_is_valid_ipv4(eff_nm) ||
        !api_is_valid_ipv4(eff_gw)) {
        return "static_ip_enabled requires valid static_ip, netmask, and gateway";
    }
    return NULL;
}

size_t api_utf8_prefix_len(const char *s, size_t max_bytes)
{
    size_t len = strlen(s);
    if (len <= max_bytes) {
        return len;
    }
    len = max_bytes;
    /* s[len] is the first byte cut off. While it is a continuation byte
     * (10xxxxxx), the character it belongs to started inside the prefix:
     * back up to that character's lead byte and cut before it. */
    while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80) {
        len--;
    }
    return len;
}

bool api_state_change_is_logged(bool was_on, int was_effect, bool on, int effect)
{
    return was_on != on || was_effect != effect;
}
