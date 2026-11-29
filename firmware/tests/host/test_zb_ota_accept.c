// SPDX-License-Identifier: GPL-3.0-only
/**
 * test_zb_ota_accept.c — BUG-154: Zigbee OTA image accept/reject policy.
 *
 * The pure decision function the OTA client applies to every offered
 * image (QueryNextImageResponse and the block stream's file header):
 * identity must match zb_identity.h exactly, and the offered fileVersion
 * must be STRICTLY greater than the running packed version
 * (ota-architecture.md §3.4; D1.2's strictly-newer rule via D1.4 packing).
 */

#include "unity.h"
#include "zb_ota_accept.h"
#include "zb_identity.h"

#include <stddef.h>

/* Running version used throughout: v1.1.0 → 0x00010100 (D1.4). */
#define RUNNING 0x00010100u
/* The production image type, which every shipped build runs under. */
#define PROD ALURIX_ZB_IMAGE_TYPE

static zb_ota_image_identity_t offer(uint16_t mfr, uint16_t type, uint32_t ver)
{
    zb_ota_image_identity_t id = {
        .manufacturer_code = mfr,
        .image_type = type,
        .file_version = ver,
    };
    return id;
}

void setUp(void) {}
void tearDown(void) {}

/* ---- Accept path ---- */

static void test_accepts_strictly_newer_with_our_identity(void)
{
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE,
                                       ALURIX_ZB_IMAGE_TYPE, 0x00010101u);
    TEST_ASSERT_EQUAL(ZB_OTA_ACCEPT, zb_ota_evaluate_image(&id, PROD, RUNNING));
}

static void test_accepts_major_bump(void)
{
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE,
                                       ALURIX_ZB_IMAGE_TYPE, 0x00020000u);
    TEST_ASSERT_EQUAL(ZB_OTA_ACCEPT, zb_ota_evaluate_image(&id, PROD, RUNNING));
}

static void test_dev_build_with_packed_zero_accepts_any_release(void)
{
    /* A build with no parseable base version packs 0 — every real release
     * must still be installable. */
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE,
                                       ALURIX_ZB_IMAGE_TYPE, 0x00000100u);
    TEST_ASSERT_EQUAL(ZB_OTA_ACCEPT, zb_ota_evaluate_image(&id, PROD, 0x00000000u));
}

/* ---- Identity rejections ---- */

static void test_rejects_wrong_manufacturer(void)
{
    /* 0x1037 is NXP's real code — the placeholder this firmware used to
     * advertise. An image keyed to it must be ignored. */
    zb_ota_image_identity_t id = offer(0x1037, ALURIX_ZB_IMAGE_TYPE, 0x00020000u);
    TEST_ASSERT_EQUAL(ZB_OTA_REJECT_MANUFACTURER,
                      zb_ota_evaluate_image(&id, PROD, RUNNING));
}

static void test_rejects_wrong_image_type(void)
{
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE, 0x1011,
                                       0x00020000u);
    TEST_ASSERT_EQUAL(ZB_OTA_REJECT_IMAGE_TYPE,
                      zb_ota_evaluate_image(&id, PROD, RUNNING));
}

static void test_identity_checked_before_version(void)
{
    /* A foreign downgrade reports the identity mismatch, not "downgrade" —
     * the verdict names what actually disqualified the image. */
    zb_ota_image_identity_t id = offer(0x131B, ALURIX_ZB_IMAGE_TYPE, 0x00000001u);
    TEST_ASSERT_EQUAL(ZB_OTA_REJECT_MANUFACTURER,
                      zb_ota_evaluate_image(&id, PROD, RUNNING));
}

static void test_null_offer_is_rejected(void)
{
    TEST_ASSERT_EQUAL(ZB_OTA_REJECT_MANUFACTURER,
                      zb_ota_evaluate_image(NULL, PROD, RUNNING));
}

/* ---- BUG-314: production and bench image types never cross ---- */

static void test_production_build_rejects_a_bench_package(void)
{
    /* A newer bench package must never install on a shipped lamp, even if
     * someone forces it past the coordinator. */
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE,
                                       ALURIX_ZB_IMAGE_TYPE_BENCH, 0x00090000u);
    TEST_ASSERT_EQUAL(ZB_OTA_REJECT_IMAGE_TYPE,
                      zb_ota_evaluate_image(&id, PROD, RUNNING));
}

static void test_bench_build_accepts_a_bench_package(void)
{
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE,
                                       ALURIX_ZB_IMAGE_TYPE_BENCH, 0x00090000u);
    TEST_ASSERT_EQUAL(ZB_OTA_ACCEPT,
                      zb_ota_evaluate_image(&id, ALURIX_ZB_IMAGE_TYPE_BENCH,
                                            0x00000100u));
}

static void test_bench_build_rejects_a_production_release(void)
{
    /* The other direction: production's index (0x500 and up) is no longer
     * a candidate for the bench DUT — the BUG-309 ranking trap cannot recur. */
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE,
                                       ALURIX_ZB_IMAGE_TYPE, 0x00000501u);
    TEST_ASSERT_EQUAL(ZB_OTA_REJECT_IMAGE_TYPE,
                      zb_ota_evaluate_image(&id, ALURIX_ZB_IMAGE_TYPE_BENCH,
                                            0x00000100u));
}

static void test_bench_type_differs_from_production(void)
{
    TEST_ASSERT_NOT_EQUAL(ALURIX_ZB_IMAGE_TYPE, ALURIX_ZB_IMAGE_TYPE_BENCH);
    TEST_ASSERT_EQUAL_HEX16(0xB010, ALURIX_ZB_IMAGE_TYPE_BENCH);
}

/* ---- Downgrade refusal (strictly greater) ---- */

static void test_rejects_equal_version(void)
{
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE,
                                       ALURIX_ZB_IMAGE_TYPE, RUNNING);
    TEST_ASSERT_EQUAL(ZB_OTA_REJECT_DOWNGRADE,
                      zb_ota_evaluate_image(&id, PROD, RUNNING));
}

static void test_rejects_older_version(void)
{
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE,
                                       ALURIX_ZB_IMAGE_TYPE, 0x00010003u);
    TEST_ASSERT_EQUAL(ZB_OTA_REJECT_DOWNGRADE,
                      zb_ota_evaluate_image(&id, PROD, RUNNING));
}

static void test_packed_compare_is_numeric_not_per_field(void)
{
    /* 0x00010100 (1.1.0) vs 0x00000A0A (0.10.10): packing preserves
     * ordering because each component owns one byte (why >255 fails the
     * build in set_version.py). */
    zb_ota_image_identity_t id = offer(ALURIX_ZB_MANUFACTURER_CODE,
                                       ALURIX_ZB_IMAGE_TYPE, 0x00000A0Au);
    TEST_ASSERT_EQUAL(ZB_OTA_REJECT_DOWNGRADE,
                      zb_ota_evaluate_image(&id, PROD, RUNNING));
}

/* ---- STATUS_BUSY handling (review finding on PR #225) ---- */

static void test_busy_is_not_terminal_during_active_transfer(void)
{
    /* BUSY = "another download in progress, deny NEW image": a rejected
     * second offer. Treating it as terminal would esp_ota_abort a live
     * download that ZBOSS keeps streaming. */
    TEST_ASSERT_FALSE(zb_ota_busy_is_terminal(true));
}

static void test_busy_is_terminal_when_idle(void)
{
    /* With no transfer active there is nothing to protect — funnel through
     * the normal cleanup so state can never wedge. */
    TEST_ASSERT_TRUE(zb_ota_busy_is_terminal(false));
}

/* ---- Verdict names (used in logs / event log) ---- */

static void test_verdict_names(void)
{
    TEST_ASSERT_EQUAL_STRING("accept", zb_ota_verdict_name(ZB_OTA_ACCEPT));
    TEST_ASSERT_EQUAL_STRING("wrong-manufacturer",
                             zb_ota_verdict_name(ZB_OTA_REJECT_MANUFACTURER));
    TEST_ASSERT_EQUAL_STRING("wrong-image-type",
                             zb_ota_verdict_name(ZB_OTA_REJECT_IMAGE_TYPE));
    TEST_ASSERT_EQUAL_STRING("downgrade-refused",
                             zb_ota_verdict_name(ZB_OTA_REJECT_DOWNGRADE));
}

/* ---- Identity constants themselves (BUG-153, §3.4) ---- */

static void test_identity_is_the_decided_tuple(void)
{
    TEST_ASSERT_EQUAL_HEX16(0xFA2C, ALURIX_ZB_MANUFACTURER_CODE);
    TEST_ASSERT_EQUAL_HEX16(0x1010, ALURIX_ZB_IMAGE_TYPE);
    TEST_ASSERT_EQUAL_STRING("Alurix-Lamp-01", ALURIX_ZB_MODEL_IDENTIFIER);
}

/* ---- BUG-311: OTA-server discovery retry backoff ---- */

static void test_discovery_retry_starts_at_30s_and_doubles(void)
{
    TEST_ASSERT_EQUAL_UINT32(30u * 1000u, zb_ota_discovery_retry_ms(0));
    TEST_ASSERT_EQUAL_UINT32(60u * 1000u, zb_ota_discovery_retry_ms(1));
    TEST_ASSERT_EQUAL_UINT32(120u * 1000u, zb_ota_discovery_retry_ms(2));
    TEST_ASSERT_EQUAL_UINT32(240u * 1000u, zb_ota_discovery_retry_ms(3));
}

static void test_discovery_retry_caps_at_one_hour(void)
{
    /* 30 s * 2^7 = 3840 s > 1 h: from attempt 7 on the cap holds. */
    TEST_ASSERT_EQUAL_UINT32(1920u * 1000u, zb_ota_discovery_retry_ms(6));
    TEST_ASSERT_EQUAL_UINT32(3600u * 1000u, zb_ota_discovery_retry_ms(7));
    TEST_ASSERT_EQUAL_UINT32(3600u * 1000u, zb_ota_discovery_retry_ms(8));
    TEST_ASSERT_EQUAL_UINT32(3600u * 1000u, zb_ota_discovery_retry_ms(1000));
    /* A coordinator with no OTA server must never be polled faster than
     * that, and never overflow into a zero/short delay (UINT_MAX attempt). */
    TEST_ASSERT_EQUAL_UINT32(3600u * 1000u, zb_ota_discovery_retry_ms(4294967295u));
}

static void test_discovery_retry_is_monotonic(void)
{
    uint32_t prev = 0;
    for (unsigned i = 0; i < 12; i++) {
        uint32_t d = zb_ota_discovery_retry_ms(i);
        TEST_ASSERT_TRUE(d >= prev);
        TEST_ASSERT_TRUE(d >= 30u * 1000u);
        prev = d;
    }
}

/* ---- BUG-348: which discovery failures reach the persistent log ---- */

static void test_discovery_first_failure_is_logged(void)
{
    /* The whole defect: a lamp that never found a server wrote nothing. */
    TEST_ASSERT_TRUE(zb_ota_discovery_should_log(0));
}

static void test_discovery_backoff_ramp_is_not_logged(void)
{
    for (unsigned a = 1; a < 7; a++) {
        TEST_ASSERT_FALSE(zb_ota_discovery_should_log(a));
    }
}

static void test_discovery_first_retry_at_cap_is_logged_then_daily(void)
{
    TEST_ASSERT_TRUE(zb_ota_discovery_should_log(7));    /* first 1 h retry */
    TEST_ASSERT_FALSE(zb_ota_discovery_should_log(8));
    TEST_ASSERT_FALSE(zb_ota_discovery_should_log(30));
    TEST_ASSERT_TRUE(zb_ota_discovery_should_log(31));   /* 24 h later */
    TEST_ASSERT_TRUE(zb_ota_discovery_should_log(55));
}

static void test_discovery_log_volume_is_bounded(void)
{
    /* Ten days of failing discovery: the 7 ramp attempts plus 240 hourly
     * retries must produce about a dozen lines, not hundreds. */
    unsigned lines = 0;
    for (unsigned a = 0; a < 7u + 240u; a++) {
        lines += zb_ota_discovery_should_log(a) ? 1u : 0u;
    }
    TEST_ASSERT_TRUE(lines >= 11u && lines <= 12u);
}

static void test_discovery_log_survives_huge_attempt_counts(void)
{
    /* No overflow walk-down: the count saturates at UINT_MAX in main.c. */
    (void)zb_ota_discovery_should_log(4294967295u);
    TEST_PASS();
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_accepts_strictly_newer_with_our_identity);
    RUN_TEST(test_accepts_major_bump);
    RUN_TEST(test_dev_build_with_packed_zero_accepts_any_release);
    RUN_TEST(test_rejects_wrong_manufacturer);
    RUN_TEST(test_rejects_wrong_image_type);
    RUN_TEST(test_identity_checked_before_version);
    RUN_TEST(test_null_offer_is_rejected);
    RUN_TEST(test_production_build_rejects_a_bench_package);
    RUN_TEST(test_bench_build_accepts_a_bench_package);
    RUN_TEST(test_bench_build_rejects_a_production_release);
    RUN_TEST(test_bench_type_differs_from_production);
    RUN_TEST(test_rejects_equal_version);
    RUN_TEST(test_rejects_older_version);
    RUN_TEST(test_packed_compare_is_numeric_not_per_field);
    RUN_TEST(test_busy_is_not_terminal_during_active_transfer);
    RUN_TEST(test_busy_is_terminal_when_idle);
    RUN_TEST(test_verdict_names);
    RUN_TEST(test_identity_is_the_decided_tuple);
    RUN_TEST(test_discovery_retry_starts_at_30s_and_doubles);
    RUN_TEST(test_discovery_retry_caps_at_one_hour);
    RUN_TEST(test_discovery_retry_is_monotonic);
    RUN_TEST(test_discovery_first_failure_is_logged);
    RUN_TEST(test_discovery_backoff_ramp_is_not_logged);
    RUN_TEST(test_discovery_first_retry_at_cap_is_logged_then_daily);
    RUN_TEST(test_discovery_log_volume_is_bounded);
    RUN_TEST(test_discovery_log_survives_huge_attempt_counts);
    return UNITY_END();
}
