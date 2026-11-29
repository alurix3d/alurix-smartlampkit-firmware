// SPDX-License-Identifier: GPL-3.0-only
/**
 * Host unit tests for Zigbee test-only steering channel mask (BUG-463).
 *
 * Exercises:
 *   1. Channel-to-mask conversion (valid IEEE 802.15.4 2.4 GHz channels 11..26,
 *      clear sentinel 0, out-of-range values).
 *   2. Persistence in /littlefs/zb_test_ch (round-trip write + read, clear
 *      removes file and falls back to default mask, missing/corrupt file falls
 *      back cleanly).
 *   3. Serial command handler `TEST:ZB_CHANNEL <ch>` (valid channels, clear 0,
 *      bad syntax, out-of-range, non-matching lines) and dispatch through
 *      `event_log_set_test_cmd_sink` + `event_log_inject_serial_line_for_test`.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "zb_test_channel.h"

static int s_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        s_failures++; \
    } \
} while (0)

static void make_temp_path(char *buf, size_t buf_sz)
{
    snprintf(buf, buf_sz, "/tmp/zb_test_ch_%ld_XXXXXX", (long)getpid());
    int fd = mkstemp(buf);
    if (fd >= 0) {
        close(fd);
        unlink(buf);
    }
}

static void test_channel_to_mask(void)
{
    CHECK(zb_test_channel_to_mask(11) == (1u << 11), "ch 11 mask");
    CHECK(zb_test_channel_to_mask(20) == 0x00100000u, "ch 20 mask");
    CHECK(zb_test_channel_to_mask(25) == 0x02000000u, "ch 25 mask");
    CHECK(zb_test_channel_to_mask(26) == (1u << 26), "ch 26 mask");

    CHECK(zb_test_channel_to_mask(0) == 0u, "ch 0 returns 0");
    CHECK(zb_test_channel_to_mask(10) == 0u, "ch 10 rejected");
    CHECK(zb_test_channel_to_mask(27) == 0u, "ch 27 rejected");
    CHECK(zb_test_channel_to_mask(-1) == 0u, "ch -1 rejected");
    CHECK(zb_test_channel_to_mask(255) == 0u, "ch 255 rejected");
}

static void test_file_persistence_and_fallback(void)
{
    char path[128];
    make_temp_path(path, sizeof(path));

    /* Missing file -> returns caller's fallback mask */
    CHECK(zb_test_channel_read_mask(path, ZB_TEST_ALL_CHANNELS_MASK) ==
          ZB_TEST_ALL_CHANNELS_MASK, "missing file uses all-channels fallback");
    CHECK(zb_test_channel_read_mask(path, 0x00100000u) ==
          0x00100000u, "missing file uses custom Kconfig fallback");

    /* Write ch 20 -> reads 0x00100000 */
    CHECK(zb_test_channel_write(path, 20) == 0, "write ch 20 succeeds");
    CHECK(zb_test_channel_read_mask(path, ZB_TEST_ALL_CHANNELS_MASK) ==
          0x00100000u, "persisted ch 20 overrides fallback");

    /* Write ch 25 -> reads 0x02000000 */
    CHECK(zb_test_channel_write(path, 25) == 0, "write ch 25 succeeds");
    CHECK(zb_test_channel_read_mask(path, ZB_TEST_ALL_CHANNELS_MASK) ==
          0x02000000u, "persisted ch 25 overrides fallback");

    /* Write ch 0 -> removes file and restores fallback */
    CHECK(zb_test_channel_write(path, 0) == 0, "write ch 0 clears override");
    CHECK(access(path, F_OK) != 0, "ch 0 unlinks override file");
    CHECK(zb_test_channel_read_mask(path, ZB_TEST_ALL_CHANNELS_MASK) ==
          ZB_TEST_ALL_CHANNELS_MASK, "cleared override restores fallback");

    /* Invalid channel write rejected */
    CHECK(zb_test_channel_write(path, 9) != 0, "write ch 9 rejected");
    CHECK(zb_test_channel_write(path, 28) != 0, "write ch 28 rejected");

    /* Corrupt file contents -> safely falls back */
    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL, "create corrupt file");
    if (fp) {
        fputs("not-a-channel\n", fp);
        fclose(fp);
    }
    CHECK(zb_test_channel_read_mask(path, ZB_TEST_ALL_CHANNELS_MASK) ==
          ZB_TEST_ALL_CHANNELS_MASK, "corrupt file falls back");

    fp = fopen(path, "w");
    if (fp) {
        fputs("99\n", fp);
        fclose(fp);
    }
    CHECK(zb_test_channel_read_mask(path, ZB_TEST_ALL_CHANNELS_MASK) ==
          ZB_TEST_ALL_CHANNELS_MASK, "out-of-range file value falls back");

    unlink(path);
}

static void test_command_handler_and_event_log_sink(void)
{
    char path[128];
    char resp[128];
    make_temp_path(path, sizeof(path));

    /* Unrelated commands are not claimed */
    CHECK(!zb_test_channel_handle_cmd("TEST:GET_HEAP", path, resp, sizeof(resp)),
          "TEST:GET_HEAP not claimed");
    CHECK(!zb_test_channel_handle_cmd("DUMP_LOG", path, resp, sizeof(resp)),
          "DUMP_LOG not claimed");

    /* Valid channel 20 */
    CHECK(zb_test_channel_handle_cmd("TEST:ZB_CHANNEL 20", path, resp, sizeof(resp)),
          "TEST:ZB_CHANNEL 20 claimed");
    CHECK(strstr(resp, "TEST_OK") != NULL && strstr(resp, "0x00100000") != NULL,
          "TEST:ZB_CHANNEL 20 response carries mask 0x00100000");
    CHECK(zb_test_channel_read_mask(path, ZB_TEST_ALL_CHANNELS_MASK) == 0x00100000u,
          "TEST:ZB_CHANNEL 20 persisted");

    /* Valid channel 25 */
    CHECK(zb_test_channel_handle_cmd("TEST:ZB_CHANNEL 25", path, resp, sizeof(resp)),
          "TEST:ZB_CHANNEL 25 claimed");
    CHECK(strstr(resp, "TEST_OK") != NULL && strstr(resp, "0x02000000") != NULL,
          "TEST:ZB_CHANNEL 25 response carries mask 0x02000000");

    /* Clear with 0 */
    CHECK(zb_test_channel_handle_cmd("TEST:ZB_CHANNEL 0", path, resp, sizeof(resp)),
          "TEST:ZB_CHANNEL 0 claimed");
    CHECK(strstr(resp, "TEST_OK") != NULL && strstr(resp, "0x07fff800") != NULL,
          "TEST:ZB_CHANNEL 0 response carries default mask");
    CHECK(access(path, F_OK) != 0, "TEST:ZB_CHANNEL 0 removed file");

    /* Invalid inputs produce TEST_ERR */
    const char *bad_cmds[] = {
        "TEST:ZB_CHANNEL",
        "TEST:ZB_CHANNEL ",
        "TEST:ZB_CHANNEL 10",
        "TEST:ZB_CHANNEL 27",
        "TEST:ZB_CHANNEL -5",
        "TEST:ZB_CHANNEL 20trailing",
        "TEST:ZB_CHANNEL abc",
    };
    for (size_t i = 0; i < sizeof(bad_cmds) / sizeof(bad_cmds[0]); i++) {
        resp[0] = '\0';
        CHECK(zb_test_channel_handle_cmd(bad_cmds[i], path, resp, sizeof(resp)),
              "malformed TEST:ZB_CHANNEL still claimed");
        CHECK(strncmp(resp, "TEST_ERR", 8) == 0,
              "malformed TEST:ZB_CHANNEL returns TEST_ERR");
    }

    /* End-to-end serial sink check */
    zb_test_channel_set_path_for_test(path);
    CHECK(zb_test_channel_serial_sink("TEST:ZB_CHANNEL 20"),
          "serial sink claims TEST:ZB_CHANNEL 20");
    CHECK(zb_test_channel_read_mask(path, ZB_TEST_ALL_CHANNELS_MASK) == 0x00100000u,
          "serial sink persisted ch 20");
    CHECK(zb_test_channel_serial_sink("TEST:ZB_CHANNEL 0"),
          "serial sink claims TEST:ZB_CHANNEL 0");
    CHECK(access(path, F_OK) != 0,
          "serial sink cleared override on TEST:ZB_CHANNEL 0");
    CHECK(!zb_test_channel_serial_sink("TEST:GET_HEAP"),
          "serial sink ignores unrelated commands");
    zb_test_channel_set_path_for_test(NULL);

    unlink(path);
}

int main(void)
{
    test_channel_to_mask();
    test_file_persistence_and_fallback();
    test_command_handler_and_event_log_sink();

    if (s_failures > 0) {
        fprintf(stderr, "%d test failure(s)\n", s_failures);
        return 1;
    }
    printf("All zb_test_channel tests passed.\n");
    return 0;
}
