// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Test-only Zigbee steering channel lock (BUG-463)
 *
 * Pure C implementation with no ESP-IDF / ZBOSS dependencies so it compiles
 * directly in host C unit tests (`firmware/tests/host/test_zb_test_channel.c`)
 * as well as in `--test-api` Zigbee firmware builds.
 *
 * Excluded completely from production firmware builds (`!CONFIG_SMARTLAMP_TEST_API`).
 */

#if defined(__has_include)
#if __has_include("sdkconfig.h")
#include "sdkconfig.h"
#endif
#endif

#if defined(CONFIG_SMARTLAMP_TEST_API) && CONFIG_SMARTLAMP_TEST_API

#include "zb_test_channel.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *s_active_path = ZB_TEST_CHANNEL_DEFAULT_PATH;

static bool mask_is_valid(uint32_t mask)
{
    return (mask != 0u) && ((mask & ~ZB_TEST_ALL_CHANNELS_MASK) == 0u);
}

uint32_t zb_test_channel_to_mask(int channel)
{
    if (channel < 11 || channel > 26) {
        return 0u;
    }
    return (uint32_t)(1u << (unsigned int)channel);
}

int zb_test_channel_write(const char *path, int channel)
{
    if (path == NULL || path[0] == '\0') {
        return -1;
    }
    if (channel == 0) {
        if (remove(path) != 0 && errno != ENOENT) {
            return -1;
        }
        return 0;
    }
    if (zb_test_channel_to_mask(channel) == 0u) {
        return -1;
    }
    FILE *fp = fopen(path, "w");
    if (fp == NULL) {
        return -1;
    }
    int rc = fprintf(fp, "%d\n", channel);
    if (fclose(fp) != 0 || rc <= 0) {
        return -1;
    }
    return 0;
}

uint32_t zb_test_channel_read_mask(const char *path, uint32_t fallback_mask)
{
    uint32_t safe_fallback = mask_is_valid(fallback_mask)
                                 ? fallback_mask
                                 : ZB_TEST_ALL_CHANNELS_MASK;
    if (path == NULL || path[0] == '\0') {
        return safe_fallback;
    }
    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        return safe_fallback;
    }
    char buf[32] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1u, fp);
    fclose(fp);
    if (n == 0u) {
        return safe_fallback;
    }
    buf[n] = '\0';

    char *end = NULL;
    errno = 0;
    long ch = strtol(buf, &end, 10);
    if (errno != 0 || end == buf) {
        return safe_fallback;
    }
    while (*end != '\0' && isspace((unsigned char)*end)) {
        end++;
    }
    if (*end != '\0' || ch < 11 || ch > 26) {
        return safe_fallback;
    }
    return zb_test_channel_to_mask((int)ch);
}

bool zb_test_channel_handle_cmd(const char *line, const char *path,
                                char *resp, size_t resp_sz)
{
    static const char prefix[] = "TEST:ZB_CHANNEL";
    const size_t prefix_len = sizeof(prefix) - 1u;

    if (line == NULL || strncmp(line, prefix, prefix_len) != 0) {
        return false;
    }
    const char *rest = line + prefix_len;
    if (*rest != '\0' && !isspace((unsigned char)*rest)) {
        return false;
    }
    while (*rest != '\0' && isspace((unsigned char)*rest)) {
        rest++;
    }
    if (*rest == '\0') {
        if (resp != NULL && resp_sz > 0u) {
            snprintf(resp, resp_sz, "TEST_ERR usage: TEST:ZB_CHANNEL <11..26|0>");
        }
        return true;
    }

    char *end = NULL;
    errno = 0;
    long ch = strtol(rest, &end, 10);
    if (errno != 0 || end == rest) {
        if (resp != NULL && resp_sz > 0u) {
            snprintf(resp, resp_sz, "TEST_ERR invalid channel");
        }
        return true;
    }
    while (*end != '\0' && isspace((unsigned char)*end)) {
        end++;
    }
    if (*end != '\0' || (ch != 0 && (ch < 11 || ch > 26))) {
        if (resp != NULL && resp_sz > 0u) {
            snprintf(resp, resp_sz, "TEST_ERR channel out of range (11..26 or 0)");
        }
        return true;
    }

    if (zb_test_channel_write(path, (int)ch) != 0) {
        if (resp != NULL && resp_sz > 0u) {
            snprintf(resp, resp_sz, "TEST_ERR write failed");
        }
        return true;
    }

    uint32_t eff_mask = (ch == 0)
                            ? ZB_TEST_ALL_CHANNELS_MASK
                            : zb_test_channel_to_mask((int)ch);
    if (resp != NULL && resp_sz > 0u) {
        snprintf(resp, resp_sz, "TEST_OK ch=%ld mask=0x%08lx",
                 ch, (unsigned long)eff_mask);
    }
    return true;
}

bool zb_test_channel_serial_sink(const char *line)
{
    char resp[96];
    resp[0] = '\0';
    if (!zb_test_channel_handle_cmd(line, s_active_path, resp, sizeof(resp))) {
        return false;
    }
    printf("%s\n", resp);
    fflush(stdout);
    return true;
}

void zb_test_channel_set_path_for_test(const char *path)
{
    s_active_path = (path != NULL && path[0] != '\0')
                        ? path
                        : ZB_TEST_CHANNEL_DEFAULT_PATH;
}

#else
/* ISO C forbids an empty translation unit in production builds. */
typedef int zb_test_channel_unused_t;
#endif /* CONFIG_SMARTLAMP_TEST_API */
