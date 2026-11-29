// SPDX-License-Identifier: GPL-3.0-only
/**
 * Host tests — USB Serial API wire envelope (BUG-157)
 *
 * REQ §11.1: the envelope is the *only* thing USB adds to the API. These
 * tests pin its bytes, because a host client and this firmware have nothing
 * else in common — a change here silently breaks every client in the field.
 * REQ §5.7: the endpoint contract carried inside it.
 */

#include "unity.h"
#include "usb_api_envelope.h"

#include <stdlib.h>
#include <string.h>

void setUp(void) {}
void tearDown(void) {}

/* --------------------------------------------------------------------- *
 * Parsing — well-formed requests
 * --------------------------------------------------------------------- */

void test_minimal_request(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_OK, usb_api_envelope_parse(
        "{\"method\":\"GET\",\"path\":\"/api/state\"}", &r));

    TEST_ASSERT_EQUAL_INT(API_GET, r.method);
    TEST_ASSERT_EQUAL_STRING("/api/state", r.path);
    TEST_ASSERT_NULL(r.id);
    TEST_ASSERT_NULL(r.body);
    cJSON_Delete(r.root);
}

void test_integer_id_is_captured(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_OK, usb_api_envelope_parse(
        "{\"id\":7,\"method\":\"POST\",\"path\":\"/api/state\",\"body\":{\"on\":true}}", &r));

    TEST_ASSERT_NOT_NULL(r.id);
    TEST_ASSERT_TRUE(cJSON_IsNumber(r.id));
    TEST_ASSERT_EQUAL_INT(7, r.id->valueint);
    TEST_ASSERT_EQUAL_INT(API_POST, r.method);
    TEST_ASSERT_NOT_NULL(r.body);
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(r.body, "on")));
    cJSON_Delete(r.root);
}

void test_string_id_is_captured(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_OK, usb_api_envelope_parse(
        "{\"id\":\"abc\",\"method\":\"DELETE\",\"path\":\"/api/notify\"}", &r));

    TEST_ASSERT_TRUE(cJSON_IsString(r.id));
    TEST_ASSERT_EQUAL_STRING("abc", r.id->valuestring);
    TEST_ASSERT_EQUAL_INT(API_DELETE, r.method);
    cJSON_Delete(r.root);
}

void test_unknown_keys_are_ignored(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_OK, usb_api_envelope_parse(
        "{\"method\":\"GET\",\"path\":\"/api/info\",\"seq\":9,\"future\":{\"x\":1}}", &r));
    TEST_ASSERT_EQUAL_STRING("/api/info", r.path);
    cJSON_Delete(r.root);
}

void test_non_object_body_is_passed_through(void)
{
    /* HTTP has always accepted a body that is not an object — the handler
     * simply finds none of its fields and applies nothing. Rejecting it here
     * would be a transport difference nobody asked for. */
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_OK, usb_api_envelope_parse(
        "{\"method\":\"POST\",\"path\":\"/api/state\",\"body\":[1,2,3]}", &r));
    TEST_ASSERT_NOT_NULL(r.body);
    TEST_ASSERT_TRUE(cJSON_IsArray(r.body));
    cJSON_Delete(r.root);
}

void test_null_body_reads_as_absent(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_OK, usb_api_envelope_parse(
        "{\"method\":\"POST\",\"path\":\"/api/update/check\",\"body\":null}", &r));
    TEST_ASSERT_NULL(r.body);
    cJSON_Delete(r.root);
}

/* --------------------------------------------------------------------- *
 * Parsing — malformed input
 * --------------------------------------------------------------------- */

void test_non_json_line(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_NOT_JSON, usb_api_envelope_parse("not json", &r));
    TEST_ASSERT_NULL(r.root);
    cJSON_Delete(r.root);
}

void test_at_command_from_modemmanager(void)
{
    /* Linux ModemManager probes a new ttyACM with AT commands. It must not
     * produce anything but a clean envelope error. */
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_NOT_JSON, usb_api_envelope_parse("AT+CGMI", &r));
    cJSON_Delete(r.root);
}

void test_json_array_is_not_an_object(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_NOT_OBJECT, usb_api_envelope_parse("[1,2,3]", &r));
    TEST_ASSERT_NOT_NULL(r.root);
    TEST_ASSERT_NULL(r.id);
    cJSON_Delete(r.root);
}

void test_empty_object_is_missing_method(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_BAD_METHOD, usb_api_envelope_parse("{}", &r));
    cJSON_Delete(r.root);
}

void test_lowercase_method_is_rejected(void)
{
    /* Uppercase is the contract. Quietly accepting "get" would make the two
     * transports differ in what they tolerate. */
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_BAD_METHOD, usb_api_envelope_parse(
        "{\"method\":\"get\",\"path\":\"/api/state\"}", &r));
    cJSON_Delete(r.root);
}

void test_unsupported_method_is_rejected(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_BAD_METHOD, usb_api_envelope_parse(
        "{\"method\":\"PUT\",\"path\":\"/api/state\"}", &r));
    cJSON_Delete(r.root);
}

void test_missing_path_is_rejected(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_BAD_PATH, usb_api_envelope_parse(
        "{\"method\":\"GET\"}", &r));
    cJSON_Delete(r.root);
}

void test_relative_path_is_rejected(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_BAD_PATH, usb_api_envelope_parse(
        "{\"method\":\"GET\",\"path\":\"api/state\"}", &r));
    cJSON_Delete(r.root);
}

void test_id_survives_an_envelope_error(void)
{
    /* The whole point of echoing an id: a host with several requests in
     * flight has to be able to correlate the failures too. */
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_BAD_PATH, usb_api_envelope_parse(
        "{\"id\":42,\"method\":\"GET\"}", &r));
    TEST_ASSERT_NOT_NULL(r.id);
    TEST_ASSERT_EQUAL_INT(42, r.id->valueint);
    cJSON_Delete(r.root);
}

void test_out_of_contract_id_type_is_not_echoed(void)
{
    usb_api_request_t r;
    TEST_ASSERT_EQUAL_INT(USB_ENV_OK, usb_api_envelope_parse(
        "{\"id\":[1],\"method\":\"GET\",\"path\":\"/api/state\"}", &r));
    TEST_ASSERT_NULL(r.id);
    cJSON_Delete(r.root);
}

/* --------------------------------------------------------------------- *
 * Reason strings
 * --------------------------------------------------------------------- */

void test_reason_strings_are_exact(void)
{
    TEST_ASSERT_NULL(usb_api_envelope_reason(USB_ENV_OK));
    TEST_ASSERT_EQUAL_STRING("Invalid envelope: not JSON",
                             usb_api_envelope_reason(USB_ENV_NOT_JSON));
    TEST_ASSERT_EQUAL_STRING("Invalid envelope: not an object",
                             usb_api_envelope_reason(USB_ENV_NOT_OBJECT));
    TEST_ASSERT_EQUAL_STRING("Invalid envelope: missing or invalid 'method'",
                             usb_api_envelope_reason(USB_ENV_BAD_METHOD));
    TEST_ASSERT_EQUAL_STRING("Invalid envelope: missing or invalid 'path'",
                             usb_api_envelope_reason(USB_ENV_BAD_PATH));
}

/* --------------------------------------------------------------------- *
 * Serialising — byte-exact, because clients parse these
 * --------------------------------------------------------------------- */

void test_response_frame_bytes(void)
{
    cJSON *id = cJSON_CreateNumber(1);
    cJSON *body = cJSON_CreateObject();
    cJSON_AddBoolToObject(body, "on", true);

    char *frame = usb_api_envelope_response(id, 200, body);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_STRING("{\"id\":1,\"status\":200,\"body\":{\"on\":true}}\n", frame);

    free(frame);
    cJSON_Delete(id);
}

void test_response_without_id_echoes_null(void)
{
    cJSON *body = cJSON_CreateObject();
    char *frame = usb_api_envelope_response(NULL, 200, body);
    TEST_ASSERT_EQUAL_STRING("{\"id\":null,\"status\":200,\"body\":{}}\n", frame);
    free(frame);
}

void test_response_with_string_id(void)
{
    cJSON *id = cJSON_CreateString("q1");
    char *frame = usb_api_envelope_response(id, 200, cJSON_CreateObject());
    TEST_ASSERT_EQUAL_STRING("{\"id\":\"q1\",\"status\":200,\"body\":{}}\n", frame);
    free(frame);
    cJSON_Delete(id);
}

void test_response_without_body_omits_the_key(void)
{
    char *frame = usb_api_envelope_response(NULL, 200, NULL);
    TEST_ASSERT_EQUAL_STRING("{\"id\":null,\"status\":200}\n", frame);
    free(frame);
}

void test_error_frame_bytes(void)
{
    cJSON *id = cJSON_CreateNumber(3);
    char *frame = usb_api_envelope_error(id, 400, "Invalid JSON");
    TEST_ASSERT_EQUAL_STRING("{\"id\":3,\"status\":400,\"error\":\"Invalid JSON\"}\n", frame);
    free(frame);
    cJSON_Delete(id);
}

void test_error_message_containing_quotes_is_escaped(void)
{
    /* The factory-reset guard message contains a JSON fragment. Emitting it
     * raw would produce a frame the client cannot parse — and the client
     * would then treat the reply as a log line and hang waiting for its id. */
    char *frame = usb_api_envelope_error(NULL, 400,
                                         "Safety: include {\"confirm\": true}");
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_STRING(
        "{\"id\":null,\"status\":400,"
        "\"error\":\"Safety: include {\\\"confirm\\\": true}\"}\n", frame);

    /* And it round-trips. */
    cJSON *parsed = cJSON_Parse(frame);
    TEST_ASSERT_NOT_NULL(parsed);
    TEST_ASSERT_EQUAL_STRING("Safety: include {\"confirm\": true}",
                             cJSON_GetObjectItem(parsed, "error")->valuestring);
    cJSON_Delete(parsed);
    free(frame);
}

void test_every_frame_ends_with_exactly_one_newline(void)
{
    /* NDJSON: the newline is the frame boundary. Two would look like an empty
     * frame; none would merge this reply into the next. */
    char *frames[2];
    frames[0] = usb_api_envelope_response(NULL, 200, cJSON_CreateObject());
    frames[1] = usb_api_envelope_error(NULL, 404, "Not found");

    for (int i = 0; i < 2; i++) {
        size_t len = strlen(frames[i]);
        TEST_ASSERT_EQUAL_CHAR('\n', frames[i][len - 1]);
        /* ...and it is the only one, or the host would see two frames. */
        TEST_ASSERT_EQUAL_PTR(&frames[i][len - 1], strchr(frames[i], '\n'));
        free(frames[i]);
    }
}

/* --------------------------------------------------------------------- *
 * Text routes
 * --------------------------------------------------------------------- */

void test_text_prefix_bytes(void)
{
    cJSON *id = cJSON_CreateNumber(5);
    char *p = usb_api_envelope_text_prefix(id, 200);
    TEST_ASSERT_EQUAL_STRING("{\"id\":5,\"status\":200,\"body\":\"", p);
    free(p);
    cJSON_Delete(id);

    char *q = usb_api_envelope_text_prefix(NULL, 200);
    TEST_ASSERT_EQUAL_STRING("{\"id\":null,\"status\":200,\"body\":\"", q);
    free(q);
}

/* Collect escaped output so a streamed frame can be asserted whole. */
typedef struct { char buf[512]; size_t len; } sink_t;

static void collect(void *ctx, const char *chunk, size_t len)
{
    sink_t *s = (sink_t *)ctx;
    if (s->len + len < sizeof(s->buf)) {
        memcpy(s->buf + s->len, chunk, len);
        s->len += len;
        s->buf[s->len] = '\0';
    }
}

void test_escape_passes_plain_text_through(void)
{
    sink_t s = { .len = 0 };
    const char *in = "=== EVENT LOG ===";
    usb_api_json_escape(in, strlen(in), collect, &s);
    TEST_ASSERT_EQUAL_STRING(in, s.buf);
}

void test_escape_handles_the_characters_a_log_actually_contains(void)
{
    sink_t s = { .len = 0 };
    const char *in = "[0:00:01.234] wifi: \"up\"\n\tpath C:\\x";
    usb_api_json_escape(in, strlen(in), collect, &s);
    TEST_ASSERT_EQUAL_STRING(
        "[0:00:01.234] wifi: \\\"up\\\"\\n\\tpath C:\\\\x", s.buf);
}

void test_escape_encodes_control_characters(void)
{
    sink_t s = { .len = 0 };
    const char in[] = { 'a', 0x01, 0x1f, 'b' };
    usb_api_json_escape(in, sizeof(in), collect, &s);
    TEST_ASSERT_EQUAL_STRING("a\\u0001\\u001fb", s.buf);
}

void test_escaped_text_frame_round_trips(void)
{
    /* The property that matters: prefix + escaped body + suffix is one
     * parseable JSON line, whatever the log contained. */
    sink_t s = { .len = 0 };
    char *prefix = usb_api_envelope_text_prefix(NULL, 200);
    collect(&s, prefix, strlen(prefix));

    const char *log = "boot: v1.2.3\nfx: \"Rainbow\"\tbri=128\n";
    usb_api_json_escape(log, strlen(log), collect, &s);
    collect(&s, USB_API_TEXT_SUFFIX, strlen(USB_API_TEXT_SUFFIX));
    free(prefix);

    TEST_ASSERT_EQUAL_CHAR('\n', s.buf[s.len - 1]);

    cJSON *parsed = cJSON_Parse(s.buf);
    TEST_ASSERT_NOT_NULL(parsed);
    TEST_ASSERT_EQUAL_INT(200, cJSON_GetObjectItem(parsed, "status")->valueint);
    TEST_ASSERT_EQUAL_STRING(log, cJSON_GetObjectItem(parsed, "body")->valuestring);
    cJSON_Delete(parsed);
}

void test_escape_tolerates_null_input(void)
{
    sink_t s = { .len = 0 };
    usb_api_json_escape(NULL, 10, collect, &s);
    usb_api_json_escape("x", 1, NULL, &s);
    TEST_ASSERT_EQUAL_UINT(0, s.len);
}

/* --------------------------------------------------------------------- */

/* --------------------------------------------------------------------- *
 * BUG-318: a subscribe line is an envelope request, not a route request
 * --------------------------------------------------------------------- */

void test_subscribe_line_is_recognised_without_method_or_path(void)
{
    usb_api_request_t req;
    TEST_ASSERT_EQUAL(USB_ENV_SUBSCRIBE,
        usb_api_envelope_parse("{\"id\":7,\"subscribe\":[\"state\"]}", &req));
    TEST_ASSERT_NOT_NULL(req.subscribe);
    TEST_ASSERT_TRUE(cJSON_IsArray(req.subscribe));
    TEST_ASSERT_EQUAL_INT(7, req.id->valueint);
    TEST_ASSERT_NULL(usb_api_envelope_reason(USB_ENV_SUBSCRIBE));
    cJSON_Delete(req.root);
}

void test_subscribe_wins_over_method_and_path(void)
{
    usb_api_request_t req;
    TEST_ASSERT_EQUAL(USB_ENV_SUBSCRIBE, usb_api_envelope_parse(
        "{\"method\":\"GET\",\"path\":\"/api/state\",\"subscribe\":[]}", &req));
    cJSON_Delete(req.root);
}

void test_request_without_subscribe_is_unchanged(void)
{
    usb_api_request_t req;
    TEST_ASSERT_EQUAL(USB_ENV_OK, usb_api_envelope_parse(
        "{\"method\":\"GET\",\"path\":\"/api/state\"}", &req));
    TEST_ASSERT_NULL(req.subscribe);
    cJSON_Delete(req.root);
}

int main(void)
{
    UNITY_BEGIN();

    RUN_TEST(test_minimal_request);
    RUN_TEST(test_integer_id_is_captured);
    RUN_TEST(test_string_id_is_captured);
    RUN_TEST(test_unknown_keys_are_ignored);
    RUN_TEST(test_non_object_body_is_passed_through);
    RUN_TEST(test_null_body_reads_as_absent);

    RUN_TEST(test_non_json_line);
    RUN_TEST(test_at_command_from_modemmanager);
    RUN_TEST(test_json_array_is_not_an_object);
    RUN_TEST(test_empty_object_is_missing_method);
    RUN_TEST(test_lowercase_method_is_rejected);
    RUN_TEST(test_unsupported_method_is_rejected);
    RUN_TEST(test_missing_path_is_rejected);
    RUN_TEST(test_relative_path_is_rejected);
    RUN_TEST(test_id_survives_an_envelope_error);
    RUN_TEST(test_out_of_contract_id_type_is_not_echoed);

    RUN_TEST(test_reason_strings_are_exact);
    RUN_TEST(test_subscribe_line_is_recognised_without_method_or_path);
    RUN_TEST(test_subscribe_wins_over_method_and_path);
    RUN_TEST(test_request_without_subscribe_is_unchanged);

    RUN_TEST(test_response_frame_bytes);
    RUN_TEST(test_response_without_id_echoes_null);
    RUN_TEST(test_response_with_string_id);
    RUN_TEST(test_response_without_body_omits_the_key);
    RUN_TEST(test_error_frame_bytes);
    RUN_TEST(test_error_message_containing_quotes_is_escaped);
    RUN_TEST(test_every_frame_ends_with_exactly_one_newline);

    RUN_TEST(test_text_prefix_bytes);
    RUN_TEST(test_escape_passes_plain_text_through);
    RUN_TEST(test_escape_handles_the_characters_a_log_actually_contains);
    RUN_TEST(test_escape_encodes_control_characters);
    RUN_TEST(test_escaped_text_frame_round_trips);
    RUN_TEST(test_escape_tolerates_null_input);

    return UNITY_END();
}
