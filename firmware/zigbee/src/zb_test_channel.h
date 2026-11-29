// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Test-only Zigbee steering channel lock (BUG-463)
 *
 * Isolates Zigbee BDB network steering onto a single 802.15.4 channel (11..26)
 * during bench testing where ZHA (channel 20) and Zigbee2MQTT (channel 25)
 * operate side-by-side on the same LAN.
 *
 * Compiled ONLY when CONFIG_SMARTLAMP_TEST_API is enabled (and in host C unit
 * tests where mocks/sdkconfig.h defines CONFIG_SMARTLAMP_TEST_API=1).
 * Production firmware compiles zero code from this module and scans all
 * channels 11..26 (0x07fff800) as standard Zigbee 3.0 requires.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** All IEEE 802.15.4 2.4 GHz channels 11..26 ((0xFFFFu << 11) == 0x07fff800). */
#define ZB_TEST_ALL_CHANNELS_MASK 0x07fff800u

/** Default LittleFS file storing the test channel override across reboots. */
#define ZB_TEST_CHANNEL_DEFAULT_PATH "/littlefs/zb_test_ch"

/**
 * Convert an 802.15.4 channel number (11..26) to its single-bit mask, or 0
 * if out of range (including sentinel 0).
 */
uint32_t zb_test_channel_to_mask(int channel);

/**
 * Persist a test channel override (11..26) to `path`, or unlink `path` when
 * `channel == 0`. Returns 0 on success, -1 on invalid channel or I/O error.
 */
int zb_test_channel_write(const char *path, int channel);

/**
 * Read the effective channel mask from `path`, falling back to `fallback_mask`
 * (or ZB_TEST_ALL_CHANNELS_MASK if `fallback_mask` itself is out of range) when
 * `path` is absent, unreadable, or corrupt.
 */
uint32_t zb_test_channel_read_mask(const char *path, uint32_t fallback_mask);

/**
 * Handle a serial line if it starts with `TEST:ZB_CHANNEL`.
 * Writes the formatted reply (`TEST_OK ...` or `TEST_ERR ...`, without trailing
 * newline) into `resp` and returns true if claimed; returns false for any
 * unrelated line.
 */
bool zb_test_channel_handle_cmd(const char *line, const char *path,
                                char *resp, size_t resp_sz);

/**
 * Serial command sink compatible with `event_log_set_test_cmd_sink()`.
 * Prints the reply line to stdout when `line` is `TEST:ZB_CHANNEL ...`.
 */
bool zb_test_channel_serial_sink(const char *line);

/** Override the persistence path used by `zb_test_channel_serial_sink` in host tests. */
void zb_test_channel_set_path_for_test(const char *path);

#ifdef __cplusplus
}
#endif
