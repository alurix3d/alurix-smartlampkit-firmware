// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Update Client Policy Unit Tests (BUG-11 / BUG-31)
 *
 * Pins the pure decision logic in custom-wifi's fw_update_policy.c:
 *   - the once-per-day automatic check cap (D6.1), and
 *   - the banner-visibility state machine over
 *     {manifest version, running version, dismissed version} (D6.2).
 * Spec: docs/ota-architecture.md §3.2.
 *
 * The real modules are compiled in (fw_update_policy.c + the shared
 * lamp_version_compare.c) — no stubs.
 */

#include "unity.h"
#include "fw_update_policy.h"

#include <stdio.h>

void setUp(void) {}
void tearDown(void) {}

/* =====================================================================
 * Daily cap (D6.1)
 * ===================================================================== */

#define T0 1756141200LL             /* an arbitrary 2026 epoch anchor */

void test_cap_allows_first_ever_check(void)
{
    TEST_ASSERT_TRUE(fw_update_cap_allows(T0, 0));
    TEST_ASSERT_TRUE(fw_update_cap_allows(T0, -1));
    /* Even with a nonsense clock, a device that never checked may check. */
    TEST_ASSERT_TRUE(fw_update_cap_allows(0, 0));
}

void test_cap_blocks_within_a_day(void)
{
    TEST_ASSERT_FALSE(fw_update_cap_allows(T0 + 1, T0));
    TEST_ASSERT_FALSE(fw_update_cap_allows(T0 + 23 * 3600, T0));
    TEST_ASSERT_FALSE(fw_update_cap_allows(T0 + FW_UPDATE_CHECK_CAP_SEC - 1, T0));
}

void test_restored_offer_exempts_one_boot_check_from_the_cap(void)
{
    /* BUG-355: a boot that restored a persisted offer may check at once,
     * inside the cap window, so the offer is installable before the page
     * opens. Without the pending flag the cap holds exactly as before. */
    TEST_ASSERT_TRUE(fw_update_auto_check_allowed(T0 + 1, T0, true));
    TEST_ASSERT_TRUE(fw_update_auto_check_allowed(T0 - 100, T0, true));   /* even clock-behind */
    TEST_ASSERT_FALSE(fw_update_auto_check_allowed(T0 + 1, T0, false));
    TEST_ASSERT_FALSE(fw_update_auto_check_allowed(T0 - 100, T0, false));
    TEST_ASSERT_TRUE(fw_update_auto_check_allowed(T0 + FW_UPDATE_CHECK_CAP_SEC, T0, false));
    TEST_ASSERT_TRUE(fw_update_auto_check_allowed(T0, 0, false));         /* never checked */
}

void test_cap_allows_after_a_day(void)
{
    TEST_ASSERT_TRUE(fw_update_cap_allows(T0 + FW_UPDATE_CHECK_CAP_SEC, T0));
    TEST_ASSERT_TRUE(fw_update_cap_allows(T0 + 3 * FW_UPDATE_CHECK_CAP_SEC, T0));
}

void test_cap_holds_when_clock_is_behind_the_stamp(void)
{
    /* now < last_check: the clock has not been re-anchored yet (or went
     * backwards). Conservative: the cap holds — fw_update_init()'s clock
     * bootstrap restores now ≥ last_check on boot, and a manual check
     * bypasses the cap entirely, so this cannot wedge the client. */
    TEST_ASSERT_FALSE(fw_update_cap_allows(T0 - 1, T0));
    TEST_ASSERT_FALSE(fw_update_cap_allows(100, T0));   /* 1970-ish clock */
}

/* =====================================================================
 * Banner visibility (D6.2)
 * ===================================================================== */

void test_banner_shows_for_strictly_newer_undismissed(void)
{
    TEST_ASSERT_TRUE(fw_update_banner_visible("1.3.0", "1.2.0", NULL));
    TEST_ASSERT_TRUE(fw_update_banner_visible("1.3.0", "1.2.0", ""));
}

void test_banner_hidden_when_not_newer(void)
{
    TEST_ASSERT_FALSE(fw_update_banner_visible("1.2.0", "1.2.0", NULL));  /* equal */
    TEST_ASSERT_FALSE(fw_update_banner_visible("1.1.9", "1.2.0", NULL));  /* older */
    /* Dev build compares as base: prod 0.4.0 vs v0.4.0-5-g… ⇒ no banner. */
    TEST_ASSERT_FALSE(fw_update_banner_visible("0.4.0", "v0.4.0-5-gabc123", NULL));
}

void test_banner_hidden_for_dismissed_version(void)
{
    /* Dismissing 1.3.0 hides 1.3.0 persistently… */
    TEST_ASSERT_FALSE(fw_update_banner_visible("1.3.0", "1.2.0", "1.3.0"));
    /* …and anything older than the dismissal… */
    TEST_ASSERT_FALSE(fw_update_banner_visible("1.2.5", "1.2.0", "1.3.0"));
    /* …but returns for a strictly newer version. */
    TEST_ASSERT_TRUE(fw_update_banner_visible("1.3.1", "1.2.0", "1.3.0"));
}

void test_banner_ignores_unparseable_dismissal(void)
{
    /* A corrupted dismissed value must not hide a real update. */
    TEST_ASSERT_TRUE(fw_update_banner_visible("1.3.0", "1.2.0", "garbage"));
}

void test_banner_fails_closed_on_garbage_versions(void)
{
    TEST_ASSERT_FALSE(fw_update_banner_visible("garbage", "1.2.0", NULL));
    TEST_ASSERT_FALSE(fw_update_banner_visible("1.3.0", "unknown", NULL));
    TEST_ASSERT_FALSE(fw_update_banner_visible(NULL, "1.2.0", NULL));
}

/* =====================================================================
 * Install entry gate (D6.3/D6.6 + the post-verify pre-reboot window)
 * ===================================================================== */

void test_install_allowed_happy_path(void)
{
    TEST_ASSERT_TRUE(fw_update_install_allowed(true, true, false, false));
}

void test_install_refused_without_fresh_check(void)
{
    /* A boot-restored banner offer (no url/sha256) must not install. */
    TEST_ASSERT_FALSE(fw_update_install_allowed(false, true, false, false));
}

void test_install_refused_without_update(void)
{
    /* The D1.2 compare gate doubles as the no-downgrade path. */
    TEST_ASSERT_FALSE(fw_update_install_allowed(true, false, false, false));
}

void test_install_refused_while_reboot_pending(void)
{
    /* The review-found bug: after on_verified_cb the engine is idle and
     * update_available still true, but otadata already points at the
     * freshly written slot — a second install in the ~2 s pre-reboot
     * window would erase it. reboot_pending must refuse. */
    TEST_ASSERT_FALSE(fw_update_install_allowed(true, true, true, false));
}

void test_install_refused_while_download_in_progress(void)
{
    TEST_ASSERT_FALSE(fw_update_install_allowed(true, true, false, true));
}

/* =====================================================================
 * Build-date parsing (__DATE__) + server-Date plausibility clamp
 * ===================================================================== */

#define DAY 86400LL

void test_build_date_parses_date_macro_shapes(void)
{
    /* "Mmm dd yyyy"; single-digit days are space-padded. */
    TEST_ASSERT_EQUAL(1787616000LL,
                      (long long)fw_update_parse_build_date("Aug 25 2026"));
    TEST_ASSERT_EQUAL(1754352000LL,
                      (long long)fw_update_parse_build_date("Aug  5 2025"));
    TEST_ASSERT_EQUAL(0LL,
                      (long long)fw_update_parse_build_date("Jan  1 1970"));
}

void test_build_date_rejects_garbage(void)
{
    TEST_ASSERT_EQUAL(-1, (int)fw_update_parse_build_date(NULL));
    TEST_ASSERT_EQUAL(-1, (int)fw_update_parse_build_date(""));
    TEST_ASSERT_EQUAL(-1, (int)fw_update_parse_build_date("Foo 25 2026"));
    TEST_ASSERT_EQUAL(-1, (int)fw_update_parse_build_date("Aug 99 2026"));
    TEST_ASSERT_EQUAL(-1, (int)fw_update_parse_build_date("Aug 25 26"));
}

void test_clamp_accepts_plausible_dates(void)
{
    const int64_t build = 1787616000LL;   /* Aug 25 2026 */
    TEST_ASSERT_EQUAL(build + DAY,
                      (long long)fw_update_clamp_server_time(build + DAY, build));
    TEST_ASSERT_EQUAL(build + 300 * DAY,
        (long long)fw_update_clamp_server_time(build + 300 * DAY, build));
    /* CW-12: multi-year post-build field lifetime (e.g. 3 years later) must
     * remain plausible so the daily cap does not permanently break after 1 year. */
    TEST_ASSERT_EQUAL(build + 3 * 365 * DAY,
        (long long)fw_update_clamp_server_time(build + 3 * 365 * DAY, build));
    /* Exactly at the bound is still plausible. */
    TEST_ASSERT_EQUAL(build + FW_UPDATE_MAX_DATE_AHEAD_SEC,
        (long long)fw_update_clamp_server_time(
            build + FW_UPDATE_MAX_DATE_AHEAD_SEC, build));
}

void test_clamp_rejects_implausible_dates(void)
{
    const int64_t build = 1787616000LL;
    /* Poisoned far-future Date: would wedge the forward-only clock. */
    TEST_ASSERT_EQUAL(0, (int)fw_update_clamp_server_time(
        build + FW_UPDATE_MAX_DATE_AHEAD_SEC + 1, build));
    TEST_ASSERT_EQUAL(0, (int)fw_update_clamp_server_time(
        build + 50 * 365 * DAY, build));
    /* Before the build date: the binary provably predates the response. */
    TEST_ASSERT_EQUAL(0, (int)fw_update_clamp_server_time(build - DAY, build));
    /* Absent / nonsense header values. */
    TEST_ASSERT_EQUAL(0, (int)fw_update_clamp_server_time(0, build));
    TEST_ASSERT_EQUAL(0, (int)fw_update_clamp_server_time(-1, build));
}

void test_clamp_without_build_epoch_keeps_positive_times(void)
{
    /* Unparseable __DATE__ (build_epoch 0): upper bound off, but the
     * positive-value sanity still applies. */
    TEST_ASSERT_EQUAL(1787616000LL,
                      (long long)fw_update_clamp_server_time(1787616000LL, 0));
    TEST_ASSERT_EQUAL(0, (int)fw_update_clamp_server_time(0, 0));
}

/* =====================================================================
 * Install URL policy (BUG-143 / BUG-254)
 * ===================================================================== */

void test_url_policy_production_is_https_only(void)
{
    TEST_ASSERT_TRUE(fw_update_install_url_allowed(
        "https://ota.alurix.io/custom-wifi/1.3.0/firmware.bin", false));
    /* Production refuses plain HTTP — BUG-143 unchanged. */
    TEST_ASSERT_FALSE(fw_update_install_url_allowed(
        "http://192.168.1.20:8919/custom-wifi/firmware.bin", false));
}

void test_url_policy_test_builds_also_allow_http(void)
{
    /* BUG-254: the bench fixture serves installs over plain HTTP; only
     * test-API builds pass allow_http=true. */
    TEST_ASSERT_TRUE(fw_update_install_url_allowed(
        "http://192.168.1.20:8919/custom-wifi/firmware.bin", true));
    TEST_ASSERT_TRUE(fw_update_install_url_allowed(
        "https://ota.alurix.io/custom-wifi/1.3.0/firmware.bin", true));
}

void test_url_policy_rejects_garbage_in_both_modes(void)
{
    const char *bad[] = {
        NULL, "", "ftp://x/fw.bin", "file:///etc/passwd",
        "https://", "http://",          /* scheme with nothing after it */
        "HTTPS://ota.alurix.io/x.bin",  /* scheme match is exact/lowercase */
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        TEST_ASSERT_FALSE(fw_update_install_url_allowed(bad[i], false));
        TEST_ASSERT_FALSE(fw_update_install_url_allowed(bad[i], true));
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_cap_allows_first_ever_check);
    RUN_TEST(test_cap_blocks_within_a_day);
    RUN_TEST(test_cap_allows_after_a_day);
    RUN_TEST(test_restored_offer_exempts_one_boot_check_from_the_cap);
    RUN_TEST(test_cap_holds_when_clock_is_behind_the_stamp);
    RUN_TEST(test_banner_shows_for_strictly_newer_undismissed);
    RUN_TEST(test_banner_hidden_when_not_newer);
    RUN_TEST(test_banner_hidden_for_dismissed_version);
    RUN_TEST(test_banner_ignores_unparseable_dismissal);
    RUN_TEST(test_banner_fails_closed_on_garbage_versions);
    RUN_TEST(test_install_allowed_happy_path);
    RUN_TEST(test_install_refused_without_fresh_check);
    RUN_TEST(test_install_refused_without_update);
    RUN_TEST(test_install_refused_while_reboot_pending);
    RUN_TEST(test_install_refused_while_download_in_progress);
    RUN_TEST(test_build_date_parses_date_macro_shapes);
    RUN_TEST(test_build_date_rejects_garbage);
    RUN_TEST(test_clamp_accepts_plausible_dates);
    RUN_TEST(test_clamp_rejects_implausible_dates);
    RUN_TEST(test_clamp_without_build_epoch_keeps_positive_times);
    RUN_TEST(test_url_policy_production_is_https_only);
    RUN_TEST(test_url_policy_test_builds_also_allow_http);
    RUN_TEST(test_url_policy_rejects_garbage_in_both_modes);
    return UNITY_END();
}
