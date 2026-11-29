// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal OTA slot choice tests (SP-04)
 *
 * REQ §6 (Setup Portal): the protocol the user picks is the firmware that
 * boots. The slots are symmetric (AGENTS.md §5) and every runtime updates
 * itself into esp_ota_get_next_update_partition(), so after any self-update a
 * firmware can sit in either slot, or in both. The portal used to boot ota_1
 * for zigbee and ota_0 for everything else: the stale copy, or a different
 * firmware, while the page called the chosen one "Ready".
 *
 * Compiles the REAL firmware/setup-portal/src/slot_detect.c; outside
 * ESP_PLATFORM only its pure choices are built. The flash reads behind
 * slot_info_t are exercised on the device (SP-004, SP-010).
 */

#include "unity.h"
#include "slot_detect.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

static void put(slot_entry_t *e, const char *name, const char *version, bool valid)
{
    memset(e, 0, sizeof(*e));
    strncpy(e->name, name, sizeof(e->name) - 1);
    strncpy(e->version, version, sizeof(e->version) - 1);
    e->valid = valid;
}

static slot_info_t slots(const char *n0, const char *v0, bool ok0,
                         const char *n1, const char *v1, bool ok1)
{
    slot_info_t info;
    put(&info.ota0, n0, v0, ok0);
    put(&info.ota1, n1, v1, ok1);
    return info;
}

/* ---- Boot: where the chosen firmware really is ---------------------- */

static void test_boot_finds_esphome_in_ota1_beside_custom_wifi(void)
{
    /* The audit's case: ESPHome updated itself into ota_1, custom-wifi was
     * later installed into ota_0, the user picks Home Assistant. The old
     * fixed map booted ota_0 — custom-wifi. */
    slot_info_t info = slots("custom-wifi", "v0.5.2", true, "esphome", "v0.5.3", true);
    TEST_ASSERT_EQUAL_INT(1, slot_choose_boot(&info, "esphome"));
    TEST_ASSERT_EQUAL_INT(0, slot_choose_boot(&info, "custom-wifi"));
    TEST_ASSERT_EQUAL_INT(-1, slot_choose_boot(&info, "zigbee"));
}

static void test_boot_finds_zigbee_in_ota0(void)
{
    /* Zigbee updates itself out of ota_1 into ota_0; its old slot then
     * gets overwritten by a Wi-Fi firmware. The fixed map booted ota_1. */
    slot_info_t info = slots("zigbee", "v0.5.3", true, "custom-wifi", "v0.5.3", true);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_boot(&info, "zigbee"));
    TEST_ASSERT_EQUAL_INT(1, slot_choose_boot(&info, "custom-wifi"));
}

static void test_boot_prefers_the_newer_of_two_copies(void)
{
    /* custom-wifi in ota_0 updates itself into ota_1: both slots hold it.
     * The fixed map booted the old ota_0 copy — a silent downgrade. */
    slot_info_t info = slots("custom-wifi", "v0.5.1", true, "custom-wifi", "v0.5.2", true);
    TEST_ASSERT_EQUAL_INT(1, slot_choose_boot(&info, "custom-wifi"));

    info = slots("zigbee", "smartlamp-zigbee-v0.6.0", true, "zigbee", "v0.5.9-3-gabc123", true);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_boot(&info, "zigbee"));
}

static void test_boot_tie_or_unparseable_version_keeps_ota0(void)
{
    slot_info_t info = slots("esphome", "v0.5.3", true, "esphome", "v0.5.3", true);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_boot(&info, "esphome"));
    info = slots("esphome", "unknown", true, "esphome", "v0.5.3", true);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_boot(&info, "esphome"));
}

static void test_boot_never_picks_an_invalid_image(void)
{
    /* A partial download keeps its descriptor (name, version) but fails
     * esp_image_verify — valid=false. Never a boot target, however new. */
    slot_info_t info = slots("custom-wifi", "v0.5.1", true, "custom-wifi", "v0.9.0", false);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_boot(&info, "custom-wifi"));

    info = slots("custom-wifi", "v0.5.1", false, "zigbee", "v0.5.1", false);
    TEST_ASSERT_EQUAL_INT(-1, slot_choose_boot(&info, "custom-wifi"));
    TEST_ASSERT_EQUAL_INT(-1, slot_choose_boot(&info, "zigbee"));
}

static void test_bad_arguments_find_nothing(void)
{
    slot_info_t info = slots("custom-wifi", "v0.5.1", true, "zigbee", "v0.5.1", true);
    TEST_ASSERT_EQUAL_INT(-1, slot_choose_boot(NULL, "custom-wifi"));
    TEST_ASSERT_EQUAL_INT(-1, slot_choose_boot(&info, NULL));
    TEST_ASSERT_EQUAL_INT(-1, slot_choose_boot(&info, ""));
    TEST_ASSERT_FALSE(slot_has_firmware(NULL, "custom-wifi"));
}

static void test_ready_means_reboot_can_boot_it(void)
{
    /* The page's "Ready" badge (slot_has_firmware) and /api/reboot
     * (slot_choose_boot) must agree, firmware by firmware. */
    const char *fws[] = {"custom-wifi", "esphome", "zigbee"};
    slot_info_t cases[] = {
        slots("custom-wifi", "v0.5.2", true, "esphome", "v0.5.3", true),
        slots("zigbee", "v0.5.3", true, "zigbee", "v0.5.2", true),
        slots("esphome", "v0.5.3", false, "empty", "", false),
        slots("invalid", "", false, "zigbee", "v0.5.0", true),
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        for (size_t f = 0; f < 3; f++) {
            TEST_ASSERT_EQUAL(slot_choose_boot(&cases[c], fws[f]) >= 0,
                              slot_has_firmware(&cases[c], fws[f]));
        }
    }
}

/* ---- otadata's verdict: a copy the bootloader rolled back from ------ */

/* esp_ota_img_states_t values (esp_ota_ops.h); slot_detect.c pins the two
 * it matches with a _Static_assert in the device build. */
#define IMG_NEW            0u
#define IMG_PENDING_VERIFY 1u
#define IMG_VALID          2u
#define IMG_INVALID        3u
#define IMG_ABORTED        4u
#define IMG_UNDEFINED      0xFFFFFFFFu

static void test_only_aborted_or_invalid_rejects_an_image(void)
{
    /* No otadata entry (ESP_ERR_NOT_FOUND — every erasing path into the
     * portal) says nothing, whatever the out-parameter holds. */
    TEST_ASSERT_FALSE(slot_ota_state_rejects(false, IMG_ABORTED));
    TEST_ASSERT_FALSE(slot_ota_state_rejects(false, IMG_INVALID));
    TEST_ASSERT_FALSE(slot_ota_state_rejects(true, IMG_UNDEFINED));
    TEST_ASSERT_FALSE(slot_ota_state_rejects(true, IMG_NEW));
    TEST_ASSERT_FALSE(slot_ota_state_rejects(true, IMG_PENDING_VERIFY));
    TEST_ASSERT_FALSE(slot_ota_state_rejects(true, IMG_VALID));
    TEST_ASSERT_TRUE(slot_ota_state_rejects(true, IMG_ABORTED));
    TEST_ASSERT_TRUE(slot_ota_state_rejects(true, IMG_INVALID));
}

static void test_boot_never_prefers_a_rolled_back_copy(void)
{
    /* custom-wifi v0.5.2 in ota_0 updates itself to v0.5.3 in ota_1, which
     * crashes before mark-valid: the rollback bootloader marks it ABORTED.
     * Newest-wins alone would boot it on every pass through the portal. */
    slot_info_t info = slots("custom-wifi", "v0.5.2", true, "custom-wifi", "v0.5.3", true);
    info.ota1.rejected = true;
    TEST_ASSERT_EQUAL_INT(0, slot_choose_boot(&info, "custom-wifi"));
    TEST_ASSERT_TRUE(slot_has_firmware(&info, "custom-wifi"));

    /* The mirror image, from a self-update out of ota_1. */
    info = slots("custom-wifi", "v0.5.3", true, "custom-wifi", "v0.5.2", true);
    info.ota0.rejected = true;
    TEST_ASSERT_EQUAL_INT(1, slot_choose_boot(&info, "custom-wifi"));

    /* Both rejected: no verdict between them, newest-wins as before. */
    info = slots("custom-wifi", "v0.5.2", true, "custom-wifi", "v0.5.3", true);
    info.ota0.rejected = info.ota1.rejected = true;
    TEST_ASSERT_EQUAL_INT(1, slot_choose_boot(&info, "custom-wifi"));
}

static void test_a_lone_rejected_copy_is_still_bootable(void)
{
    /* Only a tie-break: with one copy, the portal boots it as develop did
     * (a power cut during a first boot also leaves ABORTED behind, and a
     * download into that slot does not touch otadata, so the verdict can be
     * stale). */
    slot_info_t info = slots("zigbee", "v0.5.3", true, "custom-wifi", "v0.5.3", true);
    info.ota1.rejected = true;
    TEST_ASSERT_EQUAL_INT(1, slot_choose_boot(&info, "custom-wifi"));
    TEST_ASSERT_TRUE(slot_has_firmware(&info, "custom-wifi"));
}

static void test_target_overwrites_the_rolled_back_copy(void)
{
    /* Both slots hold custom-wifi and the newer one was rolled back from:
     * a Zigbee download must replace the rejected copy and keep the one
     * reboot would start. */
    slot_info_t info = slots("custom-wifi", "v0.5.2", true, "custom-wifi", "v0.5.3", true);
    info.ota1.rejected = true;
    TEST_ASSERT_EQUAL_INT(1, slot_choose_target_index(&info, "zigbee"));
}

/* ---- Download: which slot to overwrite ----------------------------- */

static void test_target_shipped_layout_is_unchanged(void)
{
    /* Two different firmwares: the shipped layout, as before. */
    slot_info_t info = slots("custom-wifi", "v0.5.2", true, "zigbee", "v0.5.2", true);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_target_index(&info, "esphome"));
    info = slots("esphome", "v0.5.2", true, "custom-wifi", "v0.5.2", true);
    TEST_ASSERT_EQUAL_INT(1, slot_choose_target_index(&info, "zigbee"));

    info = slots("empty", "", false, "empty", "", false);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_target_index(&info, "custom-wifi"));
    TEST_ASSERT_EQUAL_INT(0, slot_choose_target_index(&info, "esphome"));
    TEST_ASSERT_EQUAL_INT(1, slot_choose_target_index(&info, "zigbee"));
}

static void test_target_prefers_an_empty_or_broken_slot(void)
{
    slot_info_t info = slots("custom-wifi", "v0.5.2", true, "empty", "", false);
    TEST_ASSERT_EQUAL_INT(1, slot_choose_target_index(&info, "esphome"));
    info = slots("invalid", "", false, "custom-wifi", "v0.5.2", true);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_target_index(&info, "zigbee"));
}

static void test_target_replaces_an_existing_copy_in_place(void)
{
    slot_info_t info = slots("zigbee", "v0.5.1", true, "custom-wifi", "v0.5.1", true);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_target_index(&info, "zigbee"));
    TEST_ASSERT_EQUAL_INT(1, slot_choose_target_index(&info, "custom-wifi"));
}

static void test_target_overwrites_the_older_of_two_copies(void)
{
    /* custom-wifi in both slots after a self-update, user downloads Zigbee:
     * the fixed map wrote ota_1 — the NEW custom-wifi — and kept the old. */
    slot_info_t info = slots("custom-wifi", "v0.5.1", true, "custom-wifi", "v0.5.2", true);
    TEST_ASSERT_EQUAL_INT(0, slot_choose_target_index(&info, "zigbee"));
    info = slots("custom-wifi", "v0.5.3", true, "custom-wifi", "v0.5.2", true);
    TEST_ASSERT_EQUAL_INT(1, slot_choose_target_index(&info, "zigbee"));
    /* Whatever is downloaded, the copy reboot would start survives. */
    TEST_ASSERT_EQUAL_INT(1, slot_choose_target_index(&info, "esphome"));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_boot_finds_esphome_in_ota1_beside_custom_wifi);
    RUN_TEST(test_boot_finds_zigbee_in_ota0);
    RUN_TEST(test_boot_prefers_the_newer_of_two_copies);
    RUN_TEST(test_boot_tie_or_unparseable_version_keeps_ota0);
    RUN_TEST(test_boot_never_picks_an_invalid_image);
    RUN_TEST(test_bad_arguments_find_nothing);
    RUN_TEST(test_ready_means_reboot_can_boot_it);
    RUN_TEST(test_only_aborted_or_invalid_rejects_an_image);
    RUN_TEST(test_boot_never_prefers_a_rolled_back_copy);
    RUN_TEST(test_a_lone_rejected_copy_is_still_bootable);
    RUN_TEST(test_target_overwrites_the_rolled_back_copy);
    RUN_TEST(test_target_shipped_layout_is_unchanged);
    RUN_TEST(test_target_prefers_an_empty_or_broken_slot);
    RUN_TEST(test_target_replaces_an_existing_copy_in_place);
    RUN_TEST(test_target_overwrites_the_older_of_two_copies);
    return UNITY_END();
}
