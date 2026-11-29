// SPDX-License-Identifier: GPL-3.0-only
/**
 * Host tests — API route table matching (BUG-157)
 *
 * REQ §11.1: the USB Serial API resolves (method, path) through the same
 * route table the HTTP transport uses, so the two cannot drift.
 * REQ §5.7: the endpoint contract both transports serve.
 *
 * These cover the *matching rules* against a table declared here. The real
 * table in api_core.c is checked for hygiene and doc parity by
 * test_api_doc_contract.py, which parses it — linking it on the host would
 * drag in the whole firmware.
 */

#include "unity.h"
#include "api_route_match.h"

#include <string.h>

/* --------------------------------------------------------------------- */

static int stub_fn(const char *path, const cJSON *body, api_out_t *out)
{
    (void)path;
    (void)body;
    (void)out;
    return 200;
}

/* Shaped like the real table: exact paths, a placeholder route, and a
 * placeholder route with a literal segment after it. */
static const api_route_t TABLE[] = {
    { API_POST,   "/api/reboot",                  stub_fn, 0,   API_RT_REBOOTS },
    { API_POST,   "/api/factory_reset",           stub_fn, 128, API_RT_BODY_REQUIRED | API_RT_REBOOTS },
    { API_GET,    "/api/state",                   stub_fn, 0,   0 },
    { API_POST,   "/api/state",                   stub_fn, 512, API_RT_BODY_REQUIRED },
    { API_GET,    "/api/presets",                 stub_fn, 0,   0 },
    { API_POST,   "/api/presets/:slot",           stub_fn, 512, API_RT_BODY_REQUIRED },
    { API_POST,   "/api/presets/:slot/activate",  stub_fn, 0,   0 },
    { API_DELETE, "/api/presets/:slot",           stub_fn, 0,   0 },
    { API_GET,    "/api/log",                     stub_fn, 0,   API_RT_TEXT },
    { API_GET,    "/api/coredump",                stub_fn, 0,   API_RT_BLOB | API_RT_HTTP_ONLY },
    { API_DELETE, "/api/coredump",                stub_fn, 0,   API_RT_HTTP_ONLY },
};
static const size_t TABLE_COUNT = sizeof(TABLE) / sizeof(TABLE[0]);

static const api_route_t *match(api_method_t m, const char *path, bool *known)
{
    return api_route_match(TABLE, TABLE_COUNT, m, path, known);
}

void setUp(void) {}
void tearDown(void) {}

/* --------------------------------------------------------------------- *
 * Exact paths
 * --------------------------------------------------------------------- */

void test_exact_path_matches_its_method(void)
{
    bool known = false;
    const api_route_t *r = match(API_GET, "/api/state", &known);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_TRUE(known);
    TEST_ASSERT_EQUAL_INT(API_GET, r->method);
    TEST_ASSERT_EQUAL_UINT16(0, r->max_body);
}

void test_same_path_different_methods_resolve_separately(void)
{
    const api_route_t *get  = match(API_GET, "/api/state", NULL);
    const api_route_t *post = match(API_POST, "/api/state", NULL);
    TEST_ASSERT_NOT_NULL(get);
    TEST_ASSERT_NOT_NULL(post);
    TEST_ASSERT_TRUE(get != post);
    TEST_ASSERT_EQUAL_UINT16(512, post->max_body);
    TEST_ASSERT_TRUE((post->flags & API_RT_BODY_REQUIRED) != 0);
}

/* An unknown path is a 404; a known path with the wrong method is a 405.
 * The transports report these differently, so path_known has to tell them
 * apart on its own. */
void test_unknown_path_is_not_known(void)
{
    bool known = true;
    TEST_ASSERT_NULL(match(API_GET, "/api/nope", &known));
    TEST_ASSERT_FALSE(known);
}

void test_wrong_method_on_known_path_reports_path_known(void)
{
    bool known = false;
    TEST_ASSERT_NULL(match(API_DELETE, "/api/state", &known));
    TEST_ASSERT_TRUE(known);
}

void test_wrong_method_is_known_even_when_declared_after_a_miss(void)
{
    /* /api/log is the last entry — path_known must survive the scan. */
    bool known = false;
    TEST_ASSERT_NULL(match(API_POST, "/api/log", &known));
    TEST_ASSERT_TRUE(known);
}

/* --------------------------------------------------------------------- *
 * :slot placeholders
 * --------------------------------------------------------------------- */

void test_placeholder_matches_one_segment(void)
{
    const api_route_t *r = match(API_POST, "/api/presets/3", NULL);
    TEST_ASSERT_NOT_NULL(r);
    TEST_ASSERT_EQUAL_STRING("/api/presets/:slot", r->path);
}

void test_placeholder_accepts_a_non_numeric_segment(void)
{
    /* Matching is structural; the route's own handler validates the slot and
     * returns the same "Invalid slot" it always did. */
    const api_route_t *r = match(API_DELETE, "/api/presets/abc", NULL);
    TEST_ASSERT_NOT_NULL(r);
}

void test_placeholder_does_not_swallow_a_trailing_segment(void)
{
    /* The bug this guards: if :slot matched greedily, /api/presets/3/activate
     * would resolve to the save route and quietly overwrite preset 3 — which
     * is what the old single wildcard handler did for any unknown suffix. */
    const api_route_t *save = match(API_POST, "/api/presets/3", NULL);
    const api_route_t *act  = match(API_POST, "/api/presets/3/activate", NULL);
    TEST_ASSERT_NOT_NULL(save);
    TEST_ASSERT_NOT_NULL(act);
    TEST_ASSERT_TRUE(save != act);
    TEST_ASSERT_EQUAL_STRING("/api/presets/:slot/activate", act->path);
}

void test_unknown_suffix_after_placeholder_is_not_found(void)
{
    bool known = true;
    TEST_ASSERT_NULL(match(API_POST, "/api/presets/3/bogus", &known));
    TEST_ASSERT_FALSE(known);
}

void test_placeholder_requires_a_non_empty_segment(void)
{
    TEST_ASSERT_NULL(match(API_POST, "/api/presets/", NULL));
}

void test_collection_path_does_not_match_the_item_route(void)
{
    TEST_ASSERT_NULL(match(API_POST, "/api/presets", NULL));
    TEST_ASSERT_NOT_NULL(match(API_GET, "/api/presets", NULL));
}

/* --------------------------------------------------------------------- *
 * Malformed input
 * --------------------------------------------------------------------- */

void test_trailing_slash_does_not_match(void)
{
    TEST_ASSERT_NULL(match(API_GET, "/api/state/", NULL));
}

void test_empty_and_null_paths_are_rejected(void)
{
    TEST_ASSERT_NULL(match(API_GET, "", NULL));
    TEST_ASSERT_NULL(match(API_GET, NULL, NULL));
    TEST_ASSERT_NULL(match(API_GET, "/", NULL));
}

void test_path_without_leading_slash_does_not_match(void)
{
    TEST_ASSERT_NULL(match(API_GET, "api/state", NULL));
}

void test_null_table_is_rejected(void)
{
    bool known = true;
    TEST_ASSERT_NULL(api_route_match(NULL, 0, API_GET, "/api/state", &known));
    TEST_ASSERT_FALSE(known);
}

/* --------------------------------------------------------------------- *
 * httpd pattern derivation
 * --------------------------------------------------------------------- */

void test_exact_route_keeps_its_path_as_the_pattern(void)
{
    char buf[64];
    const api_route_t *r = match(API_GET, "/api/state", NULL);
    TEST_ASSERT_TRUE(api_route_http_pattern(r, buf, sizeof(buf)));
    TEST_ASSERT_EQUAL_STRING("/api/state", buf);
}

void test_placeholder_routes_collapse_to_one_wildcard_pattern(void)
{
    /* Both preset POST routes must register as the same httpd URI, or the
     * second registration is a duplicate httpd refuses. */
    char save[64];
    char act[64];
    TEST_ASSERT_TRUE(api_route_http_pattern(
        match(API_POST, "/api/presets/3", NULL), save, sizeof(save)));
    TEST_ASSERT_TRUE(api_route_http_pattern(
        match(API_POST, "/api/presets/3/activate", NULL), act, sizeof(act)));
    TEST_ASSERT_EQUAL_STRING("/api/presets/*", save);
    TEST_ASSERT_EQUAL_STRING("/api/presets/*", act);
}

void test_pattern_refuses_a_short_buffer(void)
{
    char buf[4];
    TEST_ASSERT_FALSE(api_route_http_pattern(
        match(API_GET, "/api/state", NULL), buf, sizeof(buf)));
    TEST_ASSERT_FALSE(api_route_http_pattern(
        match(API_POST, "/api/presets/3", NULL), buf, sizeof(buf)));
}

/* --------------------------------------------------------------------- *
 * Method names on the wire
 * --------------------------------------------------------------------- */

void test_method_names_round_trip(void)
{
    const api_method_t all[] = { API_GET, API_POST, API_DELETE };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        api_method_t parsed;
        const char *name = api_method_name(all[i]);
        TEST_ASSERT_NOT_NULL(name);
        TEST_ASSERT_TRUE(api_method_parse(name, &parsed));
        TEST_ASSERT_EQUAL_INT(all[i], parsed);
    }
}

void test_method_parse_is_case_sensitive_and_rejects_junk(void)
{
    api_method_t parsed;
    /* The envelope spec says uppercase; accepting "get" would be a silent
     * transport difference from HTTP. */
    TEST_ASSERT_FALSE(api_method_parse("get", &parsed));
    TEST_ASSERT_FALSE(api_method_parse("PUT", &parsed));
    TEST_ASSERT_FALSE(api_method_parse("", &parsed));
    TEST_ASSERT_FALSE(api_method_parse(NULL, &parsed));
}

void test_method_name_rejects_out_of_range(void)
{
    TEST_ASSERT_NULL(api_method_name((api_method_t)API_METHOD_COUNT));
    TEST_ASSERT_NULL(api_method_name((api_method_t)-1));
}

/* --------------------------------------------------------------------- */

/* --------------------------------------------------------------------- *
 * Reboot guard (BUG-347)
 * --------------------------------------------------------------------- */

void test_reboot_routes_are_refused_while_a_download_runs(void)
{
    const api_route_t *reboot = match(API_POST, "/api/reboot", NULL);
    const api_route_t *reset  = match(API_POST, "/api/factory_reset", NULL);
    TEST_ASSERT_NOT_NULL(reboot);
    TEST_ASSERT_NOT_NULL(reset);

    TEST_ASSERT_EQUAL_STRING(API_ERR_UPDATE_IN_PROGRESS,
                             api_route_reboot_refusal(reboot, true));
    TEST_ASSERT_EQUAL_STRING(API_ERR_UPDATE_IN_PROGRESS,
                             api_route_reboot_refusal(reset, true));
    /* Both transports send the literal verbatim, so it must be one the
     * cJSON envelope can carry without surprises: no quotes, no newline. */
    TEST_ASSERT_NULL(strchr(API_ERR_UPDATE_IN_PROGRESS, '"'));
    TEST_ASSERT_NULL(strchr(API_ERR_UPDATE_IN_PROGRESS, '\n'));
}

void test_reboot_routes_proceed_while_idle(void)
{
    const api_route_t *reboot = match(API_POST, "/api/reboot", NULL);
    TEST_ASSERT_NULL(api_route_reboot_refusal(reboot, false));
}

void test_non_reboot_routes_are_never_refused(void)
{
    /* The guard is the flag, not the path: state, presets and the log keep
     * answering during a download — the progress UI depends on it. */
    const api_route_t *state = match(API_POST, "/api/state", NULL);
    const api_route_t *log   = match(API_GET,  "/api/log", NULL);
    TEST_ASSERT_NULL(api_route_reboot_refusal(state, true));
    TEST_ASSERT_NULL(api_route_reboot_refusal(log, true));
    TEST_ASSERT_NULL(api_route_reboot_refusal(NULL, true));
}

/* --------------------------------------------------------------------- *
 * Transport guard (BUG-26)
 * --------------------------------------------------------------------- */

void test_http_only_routes_are_refused_off_http(void)
{
    const api_route_t *get = match(API_GET,    "/api/coredump", NULL);
    const api_route_t *del = match(API_DELETE, "/api/coredump", NULL);
    TEST_ASSERT_NOT_NULL(get);
    TEST_ASSERT_NOT_NULL(del);

    TEST_ASSERT_EQUAL_STRING(API_ERR_HTTP_ONLY,
                             api_route_transport_refusal(get, false));
    TEST_ASSERT_EQUAL_STRING(API_ERR_HTTP_ONLY,
                             api_route_transport_refusal(del, false));
    /* Sent verbatim inside a JSON envelope on USB. */
    TEST_ASSERT_NULL(strchr(API_ERR_HTTP_ONLY, '"'));
    TEST_ASSERT_NULL(strchr(API_ERR_HTTP_ONLY, '\n'));
}

void test_http_only_routes_proceed_over_http(void)
{
    const api_route_t *get = match(API_GET,    "/api/coredump", NULL);
    const api_route_t *del = match(API_DELETE, "/api/coredump", NULL);
    TEST_ASSERT_NULL(api_route_transport_refusal(get, true));
    TEST_ASSERT_NULL(api_route_transport_refusal(del, true));
}

void test_ordinary_routes_are_served_on_every_transport(void)
{
    /* Parity is the rule; the guard is the flag, not the path. */
    const api_route_t *state = match(API_GET, "/api/state", NULL);
    const api_route_t *log   = match(API_GET, "/api/log", NULL);
    TEST_ASSERT_NULL(api_route_transport_refusal(state, false));
    TEST_ASSERT_NULL(api_route_transport_refusal(state, true));
    TEST_ASSERT_NULL(api_route_transport_refusal(log, false));
    TEST_ASSERT_NULL(api_route_transport_refusal(NULL, false));
}

void test_a_blob_route_is_http_only_even_if_the_table_forgot_to_say_so(void)
{
    /* A binary body cannot ride in the USB line envelope whatever the row
     * says, so API_RT_BLOB alone is enough to refuse it. */
    static const api_route_t forgetful =
        { API_GET, "/api/blob", stub_fn, 0, API_RT_BLOB };
    TEST_ASSERT_EQUAL_STRING(API_ERR_HTTP_ONLY,
                             api_route_transport_refusal(&forgetful, false));
    TEST_ASSERT_NULL(api_route_transport_refusal(&forgetful, true));
}

void test_new_flags_do_not_collide_with_the_old_ones(void)
{
    const unsigned all[] = { API_RT_BODY_REQUIRED, API_RT_TEXT, API_RT_TEST_API,
                             API_RT_REBOOTS, API_RT_BLOB, API_RT_HTTP_ONLY };
    unsigned seen = 0;
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        TEST_ASSERT_EQUAL_UINT(0, seen & all[i]);
        seen |= all[i];
    }
    /* api_route_t.flags is a uint8_t. */
    TEST_ASSERT_TRUE(seen <= 0xFFu);
}

/* --------------------------------------------------------------------- *
 * HTTP cross-origin check (CW-06)
 * --------------------------------------------------------------------- */

void test_origin_get_is_always_allowed(void)
{
    TEST_ASSERT_TRUE(api_http_origin_allowed(API_GET, "https://evil.example", "192.168.4.1"));
}

void test_origin_same_origin_post_is_allowed(void)
{
    TEST_ASSERT_TRUE(api_http_origin_allowed(API_POST, "http://192.168.4.1", "192.168.4.1"));
    /* Hostnames compare case-insensitively; a port is part of both. */
    TEST_ASSERT_TRUE(api_http_origin_allowed(API_POST, "http://Alurix-Lamp.local", "alurix-lamp.local"));
    TEST_ASSERT_TRUE(api_http_origin_allowed(API_DELETE, "http://localhost:8080", "localhost:8080"));
    /* The captive sheet opens the setup page under the hijacked probe name;
     * its own POSTs carry that name as both Origin and Host. */
    TEST_ASSERT_TRUE(api_http_origin_allowed(API_POST, "http://captive.apple.com", "captive.apple.com"));
}

void test_origin_absent_is_allowed(void)
{
    /* curl, scripts and the device suites send no Origin. */
    TEST_ASSERT_TRUE(api_http_origin_allowed(API_POST, NULL, "192.168.4.1"));
    TEST_ASSERT_TRUE(api_http_origin_allowed(API_POST, "", "192.168.4.1"));
    TEST_ASSERT_TRUE(api_http_origin_allowed(API_DELETE, "  ", NULL));
}

void test_origin_cross_origin_post_and_delete_are_refused(void)
{
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_POST, "https://evil.example", "192.168.4.1"));
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_DELETE, "https://evil.example", "192.168.4.1"));
    /* Sandboxed frames, file: pages and no-referrer policies send "null". */
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_POST, "null", "192.168.4.1"));
    /* A prefix or suffix of the host is a different site. */
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_POST, "http://192.168.4.1.evil.example", "192.168.4.1"));
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_POST, "http://192.168.4.1", "192.168.4.10"));
    /* Same host on another port is another origin. */
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_POST, "http://192.168.4.1:8080", "192.168.4.1"));
    /* Non-web schemes never match. */
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_POST, "chrome-extension://abc", "abc"));
    /* An Origin with no Host to compare against cannot be proven same-site. */
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_POST, "http://192.168.4.1", NULL));
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_POST, "http://192.168.4.1", ""));
    TEST_ASSERT_FALSE(api_http_origin_allowed(API_POST, "http://", ""));
}

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_exact_path_matches_its_method);
    RUN_TEST(test_same_path_different_methods_resolve_separately);
    RUN_TEST(test_unknown_path_is_not_known);
    RUN_TEST(test_wrong_method_on_known_path_reports_path_known);
    RUN_TEST(test_wrong_method_is_known_even_when_declared_after_a_miss);

    RUN_TEST(test_placeholder_matches_one_segment);
    RUN_TEST(test_placeholder_accepts_a_non_numeric_segment);
    RUN_TEST(test_placeholder_does_not_swallow_a_trailing_segment);
    RUN_TEST(test_unknown_suffix_after_placeholder_is_not_found);
    RUN_TEST(test_placeholder_requires_a_non_empty_segment);
    RUN_TEST(test_collection_path_does_not_match_the_item_route);

    RUN_TEST(test_trailing_slash_does_not_match);
    RUN_TEST(test_empty_and_null_paths_are_rejected);
    RUN_TEST(test_path_without_leading_slash_does_not_match);
    RUN_TEST(test_null_table_is_rejected);

    RUN_TEST(test_exact_route_keeps_its_path_as_the_pattern);
    RUN_TEST(test_placeholder_routes_collapse_to_one_wildcard_pattern);
    RUN_TEST(test_pattern_refuses_a_short_buffer);

    RUN_TEST(test_method_names_round_trip);
    RUN_TEST(test_method_parse_is_case_sensitive_and_rejects_junk);
    RUN_TEST(test_method_name_rejects_out_of_range);

    RUN_TEST(test_reboot_routes_are_refused_while_a_download_runs);
    RUN_TEST(test_reboot_routes_proceed_while_idle);
    RUN_TEST(test_non_reboot_routes_are_never_refused);

    RUN_TEST(test_http_only_routes_are_refused_off_http);
    RUN_TEST(test_http_only_routes_proceed_over_http);
    RUN_TEST(test_ordinary_routes_are_served_on_every_transport);
    RUN_TEST(test_a_blob_route_is_http_only_even_if_the_table_forgot_to_say_so);
    RUN_TEST(test_new_flags_do_not_collide_with_the_old_ones);

    RUN_TEST(test_origin_get_is_always_allowed);
    RUN_TEST(test_origin_same_origin_post_is_allowed);
    RUN_TEST(test_origin_absent_is_allowed);
    RUN_TEST(test_origin_cross_origin_post_and_delete_are_refused);

    return UNITY_END();
}
