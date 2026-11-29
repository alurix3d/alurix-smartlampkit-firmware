// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Version Compare Unit Tests (BUG-11, D1.2)
 *
 * Pins the shared "strictly newer" gate (lamp_version_compare.c):
 * manifests carry bare semver, devices strip tag prefixes and
 * git-describe dev suffixes, comparison is numeric field-by-field, and
 * garbage on either side fails CLOSED (no update offered).
 * Spec: docs/ota-architecture.md §2 (D1.2).
 */

#include "unity.h"
#include "lamp_version_compare.h"

#include <string.h>

void setUp(void) {}
void tearDown(void) {}

/* =====================================================================
 * Parsing
 * ===================================================================== */

static void assert_parses_to(const char *s, int maj, int min, int pat)
{
    lamp_semver_t v;
    char msg[96];
    snprintf(msg, sizeof(msg), "'%s' should parse", s);
    TEST_ASSERT_TRUE_MESSAGE(lamp_version_parse(s, &v), msg);
    TEST_ASSERT_EQUAL(maj, v.major);
    TEST_ASSERT_EQUAL(min, v.minor);
    TEST_ASSERT_EQUAL(pat, v.patch);
}

static void assert_rejects(const char *s)
{
    lamp_semver_t v;
    char msg[96];
    snprintf(msg, sizeof(msg), "'%s' should be rejected", s);
    TEST_ASSERT_FALSE_MESSAGE(lamp_version_parse(s, &v), msg);
}

void test_parse_bare_semver(void)
{
    /* The manifest form (D2.3): bare "X.Y.Z". */
    assert_parses_to("1.3.0", 1, 3, 0);
    assert_parses_to("0.4.0", 0, 4, 0);
    assert_parses_to("10.20.30", 10, 20, 30);
}

void test_parse_compiled_forms(void)
{
    /* set_version.py output shapes (leading v, dev suffixes). */
    assert_parses_to("v1.2.3", 1, 2, 3);
    assert_parses_to("v0.4.0-5-g1a2b3c4", 0, 4, 0);
    assert_parses_to("v0.4.0-5-g1a2b3c4-dirty", 0, 4, 0);
    assert_parses_to("v0.4.0-dirty", 0, 4, 0);
}

void test_parse_full_tag_prefix(void)
{
    /* Per-firmware tag forms (§2). */
    assert_parses_to("smartlamp-wifi-v1.2.3", 1, 2, 3);
    assert_parses_to("smartlamp-portal-v0.9.1-12-gdeadbee", 0, 9, 1);
}

void test_parse_rejects_garbage(void)
{
    assert_rejects("unknown");
    assert_rejects("");
    assert_rejects("1.2");            /* truncated triple */
    assert_rejects("1.2.3.4");        /* too many fields */
    assert_rejects("1.2.3-rc1");      /* no pre-release identifiers (D1.2) */
    assert_rejects("1.-2.3");         /* negative field */
    assert_rejects(" 1.2.3");         /* leading whitespace */
    assert_rejects("1.2.3 ");         /* trailing junk */
    assert_rejects("v1.2.3-5");       /* dev suffix without -g<hash> */
    assert_rejects("v1.2.3-5-gZZZ");  /* non-hex hash */
    assert_rejects("smartlamp-wifi"); /* prefix without version */
    assert_rejects(NULL);
}

/* =====================================================================
 * Comparison + the strictly-newer gate
 * ===================================================================== */

void test_cmp_orders_numerically(void)
{
    /* Numeric, not lexicographic: 0.10.0 > 0.9.9 (D1.2). */
    lamp_semver_t a, b;
    TEST_ASSERT_TRUE(lamp_version_parse("0.10.0", &a));
    TEST_ASSERT_TRUE(lamp_version_parse("0.9.9", &b));
    TEST_ASSERT_GREATER_THAN(0, lamp_semver_cmp(&a, &b));
    TEST_ASSERT_LESS_THAN(0, lamp_semver_cmp(&b, &a));
    TEST_ASSERT_EQUAL(0, lamp_semver_cmp(&a, &a));
}

void test_newer_offered_only_when_strictly_greater(void)
{
    TEST_ASSERT_TRUE(lamp_version_is_newer("1.3.0", "1.2.9"));
    TEST_ASSERT_TRUE(lamp_version_is_newer("2.0.0", "1.9.9"));
    TEST_ASSERT_FALSE(lamp_version_is_newer("1.3.0", "1.3.0"));   /* equal */
    TEST_ASSERT_FALSE(lamp_version_is_newer("1.2.9", "1.3.0"));   /* older */
}

void test_dev_build_compares_as_base(void)
{
    /* D1.2: a dev build between tags compares as its base version — the
     * prod manifest at 0.4.0 must NOT be offered to a v0.4.0-N-g dev
     * build (equal, not strictly newer). */
    TEST_ASSERT_FALSE(lamp_version_is_newer("0.4.0", "v0.4.0-5-g1a2b3c4"));
    TEST_ASSERT_FALSE(lamp_version_is_newer("0.4.0", "v0.4.0-5-g1a2b3c4-dirty"));
    TEST_ASSERT_TRUE(lamp_version_is_newer("0.4.1", "v0.4.0-5-g1a2b3c4"));
}

void test_garbage_fails_closed(void)
{
    /* An unparseable version on either side must never offer an update. */
    TEST_ASSERT_FALSE(lamp_version_is_newer("garbage", "1.0.0"));
    TEST_ASSERT_FALSE(lamp_version_is_newer("2.0.0", "unknown"));
    TEST_ASSERT_FALSE(lamp_version_is_newer(NULL, "1.0.0"));
    TEST_ASSERT_FALSE(lamp_version_is_newer("2.0.0", NULL));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_parse_bare_semver);
    RUN_TEST(test_parse_compiled_forms);
    RUN_TEST(test_parse_full_tag_prefix);
    RUN_TEST(test_parse_rejects_garbage);
    RUN_TEST(test_cmp_orders_numerically);
    RUN_TEST(test_newer_offered_only_when_strictly_greater);
    RUN_TEST(test_dev_build_compares_as_base);
    RUN_TEST(test_garbage_fails_closed);
    return UNITY_END();
}
