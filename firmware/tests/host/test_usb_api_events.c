// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — USB Serial API event tracker tests (BUG-318)
 *
 * Compiles the REAL firmware/custom-wifi/src/usb_api_events.c against fake
 * sources and a recording emitter, and checks what a subscribed host would
 * receive: which events, in which order, with which sequence numbers, and
 * what happens when a write cannot be delivered.
 */

#include "unity.h"
#include "usb_api_events.h"

#include <stdlib.h>
#include <string.h>

/* ---- fake sources ---- */

static int  g_brightness;
static char g_thermal[16];
static bool g_thermal_oom;
static int  g_boot_calls;

static cJSON *src_state(void *ctx)
{
    (void)ctx;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "on", true);
    cJSON_AddNumberToObject(o, "brightness", g_brightness);
    return o;
}

static cJSON *src_thermal(void *ctx)
{
    (void)ctx;
    if (g_thermal_oom) {
        return NULL;
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "status", g_thermal);
    cJSON_AddNumberToObject(o, "temp_c", 40.0 + g_brightness);  /* noise */
    return o;
}

static cJSON *src_boot(void *ctx)
{
    (void)ctx;
    g_boot_calls++;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "reset_reason", "POWERON");
    return o;
}

static const usb_events_sources_t SRC = { src_state, src_thermal, src_boot, NULL };

/* ---- recording emitter ---- */

#define MAX_FRAMES 16
static char *g_frames[MAX_FRAMES];
static int   g_nframes;
static bool  g_deliver;

static bool emit(void *ctx, const char *frame)
{
    (void)ctx;
    if (g_nframes < MAX_FRAMES) {
        g_frames[g_nframes++] = strdup(frame);
    }
    return g_deliver;
}

static usb_events_t ev;

void setUp(void)
{
    memset(&ev, 0, sizeof(ev));
    g_brightness = 100;
    strcpy(g_thermal, "ok");
    g_thermal_oom = false;
    g_boot_calls = 0;
    g_nframes = 0;
    g_deliver = true;
}

void tearDown(void)
{
    for (int i = 0; i < g_nframes; i++) free(g_frames[i]);
    usb_events_subscribe(&ev, 0);
}

static cJSON *frame(int i)
{
    TEST_ASSERT_TRUE(i < g_nframes);
    size_t n = strlen(g_frames[i]);
    TEST_ASSERT_EQUAL_CHAR('\n', g_frames[i][n - 1]);
    cJSON *f = cJSON_Parse(g_frames[i]);
    TEST_ASSERT_NOT_NULL(f);
    return f;
}

static void assert_event(int i, const char *name, int seq)
{
    cJSON *f = frame(i);
    TEST_ASSERT_EQUAL_STRING(name, cJSON_GetObjectItem(f, "event")->valuestring);
    TEST_ASSERT_EQUAL_INT(seq, cJSON_GetObjectItem(f, "seq")->valueint);
    TEST_ASSERT_NULL_MESSAGE(cJSON_GetObjectItem(f, "status"),
        "an event must not look like a reply (clients key replies on status)");
    TEST_ASSERT_NULL(cJSON_GetObjectItem(f, "id"));
    TEST_ASSERT_TRUE(cJSON_IsObject(cJSON_GetObjectItem(f, "data")));
    cJSON_Delete(f);
}

static const usb_events_t *poll(void)
{
    usb_events_poll(&ev, &SRC, emit, NULL);
    return &ev;
}

/* ---- parsing ---- */

void test_parse_names_into_a_mask(void)
{
    cJSON *l = cJSON_Parse("[\"thermal\",\"state\",\"state\"]");
    uint32_t m = 0;
    TEST_ASSERT_NULL(usb_events_parse_subscribe(l, &m));
    TEST_ASSERT_EQUAL_HEX32(USB_EVT_STATE | USB_EVT_THERMAL, m);
    cJSON_Delete(l);
}

void test_parse_empty_list_unsubscribes(void)
{
    cJSON *l = cJSON_Parse("[]");
    uint32_t m = 0xFF;
    TEST_ASSERT_NULL(usb_events_parse_subscribe(l, &m));
    TEST_ASSERT_EQUAL_HEX32(0, m);
    cJSON_Delete(l);
}

void test_parse_rejects_unknown_names_and_bad_shapes(void)
{
    const char *cases[] = { "[\"pixels\"]", "\"state\"", "[1]", "{}", "null" };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        cJSON *l = cJSON_Parse(cases[i]);
        uint32_t m = 0x55;
        TEST_ASSERT_NOT_NULL_MESSAGE(usb_events_parse_subscribe(l, &m), cases[i]);
        TEST_ASSERT_EQUAL_HEX32_MESSAGE(0x55, m, "mask changed on a rejected list");
        cJSON_Delete(l);
    }
    uint32_t m = 0;
    cJSON *l = cJSON_Parse("[\"pixels\"]");
    TEST_ASSERT_EQUAL_STRING("Unknown event", usb_events_parse_subscribe(l, &m));
    cJSON_Delete(l);
}

void test_mask_to_json_is_canonical_order(void)
{
    cJSON *a = usb_events_mask_to_json(USB_EVT_BOOT | USB_EVT_STATE);
    char *s = cJSON_PrintUnformatted(a);
    TEST_ASSERT_EQUAL_STRING("[\"state\",\"boot\"]", s);
    free(s);
    cJSON_Delete(a);
}

void test_frame_bytes(void)
{
    cJSON *d = cJSON_CreateObject();
    cJSON_AddNumberToObject(d, "brightness", 7);
    char *f = usb_events_frame("state", 42, d);
    TEST_ASSERT_EQUAL_STRING("{\"event\":\"state\",\"seq\":42,\"data\":{\"brightness\":7}}\n", f);
    free(f);
}

/* ---- tracker ---- */

void test_nothing_is_sent_without_a_subscription(void)
{
    poll(); poll();
    TEST_ASSERT_EQUAL_INT(0, g_nframes);
    TEST_ASSERT_EQUAL_INT(0, g_boot_calls);
}

void test_subscribing_sends_the_baseline_in_order(void)
{
    usb_events_subscribe(&ev, USB_EVT_ALL);
    poll();
    TEST_ASSERT_EQUAL_INT(3, g_nframes);
    assert_event(0, "boot", 1);
    assert_event(1, "state", 2);
    assert_event(2, "thermal", 3);
}

void test_boot_is_sent_once_per_subscription(void)
{
    usb_events_subscribe(&ev, USB_EVT_BOOT);
    poll(); poll(); poll();
    TEST_ASSERT_EQUAL_INT(1, g_nframes);
    usb_events_subscribe(&ev, USB_EVT_BOOT);
    poll();
    TEST_ASSERT_EQUAL_INT(2, g_nframes);
    assert_event(1, "boot", 2);
}

void test_unchanged_state_is_not_repeated(void)
{
    usb_events_subscribe(&ev, USB_EVT_STATE);
    poll(); poll(); poll();
    TEST_ASSERT_EQUAL_INT(1, g_nframes);
}

void test_a_state_change_is_reported_once_with_the_new_value(void)
{
    usb_events_subscribe(&ev, USB_EVT_STATE);
    poll();
    g_brightness = 12;
    poll(); poll();
    TEST_ASSERT_EQUAL_INT(2, g_nframes);
    assert_event(1, "state", 2);
    cJSON *f = frame(1);
    TEST_ASSERT_EQUAL_INT(12,
        cJSON_GetObjectItem(cJSON_GetObjectItem(f, "data"), "brightness")->valueint);
    cJSON_Delete(f);
}

void test_thermal_fires_on_status_transition_not_on_temperature(void)
{
    usb_events_subscribe(&ev, USB_EVT_THERMAL);
    poll();
    g_brightness = 50;              /* moves temp_c only */
    poll();
    TEST_ASSERT_EQUAL_INT(1, g_nframes);
    strcpy(g_thermal, "throttling");
    poll(); poll();
    TEST_ASSERT_EQUAL_INT(2, g_nframes);
    strcpy(g_thermal, "ok");
    poll();
    TEST_ASSERT_EQUAL_INT(3, g_nframes);
}

void test_seq_continues_across_resubscribe(void)
{
    usb_events_subscribe(&ev, USB_EVT_STATE);
    poll();
    usb_events_subscribe(&ev, 0);
    g_brightness = 1;
    poll();                         /* unsubscribed: nothing, no seq */
    usb_events_subscribe(&ev, USB_EVT_STATE);
    poll();
    TEST_ASSERT_EQUAL_INT(2, g_nframes);
    assert_event(1, "state", 2);
}

void test_undelivered_event_ends_the_subscription_and_counts_seq(void)
{
    usb_events_subscribe(&ev, USB_EVT_STATE | USB_EVT_THERMAL);
    g_deliver = false;
    TEST_ASSERT_FALSE(usb_events_poll(&ev, &SRC, emit, NULL));
    TEST_ASSERT_EQUAL_HEX32(0, ev.mask);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_nframes,
        "kept writing to a host that is not reading");
    TEST_ASSERT_EQUAL_UINT32(1, ev.seq);

    g_deliver = true;
    usb_events_subscribe(&ev, USB_EVT_STATE);
    poll();
    assert_event(1, "state", 2);    /* the lost seq 1 shows as a gap */
}

void test_thermal_null_on_oom_skips_event_and_preserves_last_thermal(void)
{
    /* CW-15: when src->thermal() returns NULL on OOM, usb_events_poll() must
     * skip the cycle without emitting a malformed "thermal" frame (missing
     * "data") and without overwriting ev.last_thermal with "". */
    usb_events_subscribe(&ev, USB_EVT_THERMAL);
    poll();
    TEST_ASSERT_EQUAL_INT(1, g_nframes);
    assert_event(0, "thermal", 1);
    TEST_ASSERT_EQUAL_STRING("ok", ev.last_thermal);

    g_thermal_oom = true;
    TEST_ASSERT_TRUE(usb_events_poll(&ev, &SRC, emit, NULL));
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, g_nframes,
        "OOM in src->thermal() must not emit a dataless thermal event");
    TEST_ASSERT_EQUAL_STRING("ok", ev.last_thermal);

    /* Next poll after heap recovers sees "ok" == last_thermal and does not
     * spuriously re-emit the unchanged baseline. */
    g_thermal_oom = false;
    poll();
    TEST_ASSERT_EQUAL_INT(1, g_nframes);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_parse_names_into_a_mask);
    RUN_TEST(test_parse_empty_list_unsubscribes);
    RUN_TEST(test_parse_rejects_unknown_names_and_bad_shapes);
    RUN_TEST(test_mask_to_json_is_canonical_order);
    RUN_TEST(test_frame_bytes);
    RUN_TEST(test_nothing_is_sent_without_a_subscription);
    RUN_TEST(test_subscribing_sends_the_baseline_in_order);
    RUN_TEST(test_boot_is_sent_once_per_subscription);
    RUN_TEST(test_unchanged_state_is_not_repeated);
    RUN_TEST(test_a_state_change_is_reported_once_with_the_new_value);
    RUN_TEST(test_thermal_fires_on_status_transition_not_on_temperature);
    RUN_TEST(test_seq_continues_across_resubscribe);
    RUN_TEST(test_undelivered_event_ends_the_subscription_and_counts_seq);
    RUN_TEST(test_thermal_null_on_oom_skips_event_and_preserves_last_thermal);
    return UNITY_END();
}
