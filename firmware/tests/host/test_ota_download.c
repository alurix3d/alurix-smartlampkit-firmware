// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared OTA Download Engine Unit Tests
 *
 * BUG-250: streaming download engine extracted from the setup portal into
 * firmware/shared/src/lamp_ota_download.c. Portal contract v1 (D5.1,
 * docs/ota-architecture.md §3.1) freezes the download semantics — stream
 * to the target partition, verify SHA-256 + size before accepting — so
 * these tests pin them: SHA-256 accumulated across chunks AND across
 * Range-resume retries, size-mismatch rejection before any flash write,
 * and the BUG-18 hook guarantee (transfer_end_cb on success AND failure).
 *
 * Follows the test_wifi_reconnect.c pattern: shims first, then the REAL
 * module is compiled in via #include; the xTaskCreate shim runs the
 * download task inline so every test is synchronous and deterministic.
 * SHA-256 comes from stubs/mbedtls_sha256_host.c — a real implementation,
 * checked against the FIPS "abc" vector below.
 */
#include "unity.h"
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

#include "esp_http_client.h"
#include "mbedtls/sha256.h"

/* =====================================================================
 * Shims — FreeRTOS task API (inline execution)
 * ===================================================================== */

typedef int BaseType_t;
typedef unsigned long TickType_t;
#define pdPASS 1
#ifndef pdMS_TO_TICKS
#define pdMS_TO_TICKS(ms) (ms)
#endif

typedef void (*TaskFunc_t)(void *);

static BaseType_t xTaskCreate(TaskFunc_t func, const char *name, uint32_t stack,
                              void *param, int prio, void *handle_out)
{
    (void)name; (void)stack; (void)prio; (void)handle_out;
    if (func) func(param); /* run inline for deterministic tests */
    return pdPASS;
}

/* The engine's give-up clock (BUG-356) reads the mock esp_timer; the only
 * time that passes in these inline tests is the backoff sleep, so the
 * shim advances the clock by the delay — scaled, so a test can make each
 * backoff represent more wall-clock than it asks for. */
#include "esp_timer.h"
static int64_t s_delay_scale_us_per_ms = 1000;   /* 1 ms of delay = 1 ms */
static void vTaskDelay(TickType_t ticks)
{
    g_mock_esp_timer_us += (int64_t)ticks * s_delay_scale_us_per_ms;
}
static void vTaskDelete(void *task) { (void)task; }

/* =====================================================================
 * Shims — misc ESP-IDF
 * ===================================================================== */

static const char *esp_err_to_name(esp_err_t e)
{
    (void)e;
    return "ERR";
}

/* Wi-Fi power save — stateful, so the save/restore contract is testable */
typedef enum { WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM } wifi_ps_type_t;
static int s_wifi_ps_calls = 0;
static wifi_ps_type_t s_wifi_ps_mode = WIFI_PS_MIN_MODEM;
static bool s_wifi_ps_none_seen = false;
static esp_err_t esp_wifi_set_ps(wifi_ps_type_t ps)
{
    s_wifi_ps_calls++;
    s_wifi_ps_mode = ps;
    if (ps == WIFI_PS_NONE) s_wifi_ps_none_seen = true;
    return ESP_OK;
}
static esp_err_t esp_wifi_get_ps(wifi_ps_type_t *ps)
{
    *ps = s_wifi_ps_mode;
    return ESP_OK;
}

/* netif — STA handle lookup returns NULL (skips the IP wait loop) */
typedef struct esp_netif esp_netif_t;
typedef struct { struct { uint32_t addr; } ip; } esp_netif_ip_info_t;
static esp_netif_t *esp_netif_get_handle_from_ifkey(const char *key)
{
    (void)key;
    return NULL;
}
__attribute__((unused)) static esp_err_t esp_netif_get_ip_info(
        esp_netif_t *nif, esp_netif_ip_info_t *info)
{
    (void)nif; (void)info;
    return ESP_FAIL;
}

/* event_log capture — the last line, plus a ring of recent lines so the
 * BUG-344 retry-cause cadence can be asserted. */
#define EVENT_RING 64
static char s_last_event[192];
static char s_events[EVENT_RING][192];
static int s_event_count = 0;
static void event_log_write(const char *category, const char *fmt, ...)
{
    (void)category;
    va_list args;
    va_start(args, fmt);
    vsnprintf(s_last_event, sizeof(s_last_event), fmt, args);
    va_end(args);
    snprintf(s_events[s_event_count % EVENT_RING], sizeof(s_events[0]),
             "%s", s_last_event);
    s_event_count++;
}

/** How many captured event lines contain `needle`. */
static int events_containing(const char *needle)
{
    int n = 0;
    int limit = s_event_count < EVENT_RING ? s_event_count : EVENT_RING;
    for (int i = 0; i < limit; i++) {
        if (strstr(s_events[i], needle) != NULL) n++;
    }
    return n;
}

/* =====================================================================
 * Shims — esp_partition / esp_ota_ops (capture written bytes)
 * ===================================================================== */

typedef int esp_partition_type_t;
typedef int esp_partition_subtype_t;
#define ESP_PARTITION_TYPE_APP 0
#define ESP_PARTITION_SUBTYPE_APP_OTA_0 0x10

typedef struct {
    const char *label;
    unsigned long address;
    unsigned long size;
} esp_partition_t;

static esp_partition_t s_mock_partition = { "ota_0", 0x110000, 1310720 };
static bool s_partition_missing = false;

static const esp_partition_t *esp_partition_find_first(
        esp_partition_type_t type, esp_partition_subtype_t subtype,
        const char *label)
{
    (void)type; (void)subtype; (void)label;
    return s_partition_missing ? NULL : &s_mock_partition;
}

typedef uint32_t esp_ota_handle_t;
#define OTA_SIZE_UNKNOWN 0xffffffffu

#define OTA_CAPTURE_MAX (64 * 1024)
static uint8_t s_ota_written[OTA_CAPTURE_MAX];
static size_t s_ota_written_len = 0;
static int s_ota_begin_count = 0;
static int s_ota_end_count = 0;
static int s_ota_abort_count = 0;

static esp_err_t esp_ota_begin(const esp_partition_t *part, size_t image_size,
                               esp_ota_handle_t *handle)
{
    (void)part; (void)image_size;
    *handle = 0x0741;
    s_ota_begin_count++;
    s_ota_written_len = 0; /* begin implies the slot is (re-)erased */
    return ESP_OK;
}

static esp_err_t esp_ota_write(esp_ota_handle_t handle, const void *data, size_t size)
{
    (void)handle;
    if (s_ota_written_len + size > OTA_CAPTURE_MAX) return ESP_ERR_INVALID_SIZE;
    memcpy(s_ota_written + s_ota_written_len, data, size);
    s_ota_written_len += size;
    return ESP_OK;
}

static esp_err_t esp_ota_end(esp_ota_handle_t handle)
{
    (void)handle;
    s_ota_end_count++;
    return ESP_OK;
}

static esp_err_t esp_ota_abort(esp_ota_handle_t handle)
{
    (void)handle;
    s_ota_abort_count++;
    return ESP_OK;
}

/* =====================================================================
 * Shims — scripted esp_http_client sessions
 * ===================================================================== */

typedef struct {
    esp_err_t open_result;   /* ESP_OK or failure */
    int status_code;         /* 200 / 206 / 4xx / 5xx */
    int content_length;      /* value returned by fetch_headers */
    const uint8_t *body;     /* bytes served this session */
    size_t body_len;
    bool end_with_error;     /* after body: read() returns -1 (else EOF 0) */
    char range_header[48];   /* captured Range header, "" if none sent */
    const char *etag;        /* ETag response header served, NULL for none */
    char if_range_header[96];/* captured If-Range header, "" if none sent */
} mock_http_session_t;

static http_event_handle_cb s_event_handler = NULL;

#define MAX_SESSIONS 20
static mock_http_session_t s_sessions[MAX_SESSIONS];
static int s_session_count = 0;
static int s_session_cur = -1;   /* advanced by open() */
static size_t s_session_served = 0;
static volatile bool *g_cancel_ptr = NULL; /* safety net for exhausted scripts */
/* A CDN that never answers: every open() fails, no cancel injected — the
 * engine's own give-up (BUG-356) has to end the download. */
static bool s_open_fails_forever = false;
static int s_open_calls = 0;
/* Raise the engine's cancel flag once this many bytes have been served
 * (0 = never) — a user pressing Cancel Update mid-transfer. */
static size_t s_cancel_after_bytes = 0;
static size_t s_total_served = 0;

static void mock_http_reset(void)
{
    memset(s_sessions, 0, sizeof(s_sessions));
    s_session_count = 0;
    s_session_cur = -1;
    s_session_served = 0;
    s_open_fails_forever = false;
    s_open_calls = 0;
    s_cancel_after_bytes = 0;
    s_total_served = 0;
    s_event_handler = NULL;
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    s_event_handler = config ? config->event_handler : NULL;
    return (esp_http_client_handle_t)1;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t client,
                                     const char *key, const char *value)
{
    (void)client;
    /* Headers are set before open() — they belong to the NEXT session. */
    int next = s_session_cur + 1;
    if (strcmp(key, "Range") == 0 && next < s_session_count) {
        snprintf(s_sessions[next].range_header,
                 sizeof(s_sessions[next].range_header), "%s", value);
    }
    if (strcmp(key, "If-Range") == 0 && next < s_session_count) {
        snprintf(s_sessions[next].if_range_header,
                 sizeof(s_sessions[next].if_range_header), "%s", value);
    }
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len)
{
    (void)client; (void)write_len;
    s_open_calls++;
    if (s_open_fails_forever) {
        if (s_open_calls > 1000) { /* the give-up must fire long before this */
            if (g_cancel_ptr) *g_cancel_ptr = true;
        }
        return ESP_FAIL;
    }
    s_session_cur++;
    s_session_served = 0;
    if (s_session_cur >= s_session_count) {
        /* Script exhausted — request cancel so the engine's unlimited
         * retry loop terminates instead of hanging the test binary. */
        if (g_cancel_ptr) *g_cancel_ptr = true;
        return ESP_FAIL;
    }
    return s_sessions[s_session_cur].open_result;
}

int esp_http_client_fetch_headers(esp_http_client_handle_t client)
{
    mock_http_session_t *s = &s_sessions[s_session_cur];
    /* The real client raises HTTP_EVENT_ON_HEADER per response header
     * while fetching them — before the status code is readable. */
    if (s_event_handler && s->etag) {
        char key[] = "ETag";
        char val[96];
        snprintf(val, sizeof(val), "%s", s->etag);
        esp_http_client_event_t evt = {
            .event_id = HTTP_EVENT_ON_HEADER, .client = client,
            .header_key = key, .header_value = val,
        };
        s_event_handler(&evt);
    }
    return s->content_length;
}

int esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    (void)client;
    return s_sessions[s_session_cur].status_code;
}

int esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len)
{
    (void)client;
    mock_http_session_t *s = &s_sessions[s_session_cur];
    size_t remaining = s->body_len - s_session_served;
    if (remaining == 0) {
        return s->end_with_error ? -1 : 0;
    }
    size_t take = ((size_t)len < remaining) ? (size_t)len : remaining;
    memcpy(buffer, s->body + s_session_served, take);
    s_session_served += take;
    s_total_served += take;
    if (s_cancel_after_bytes && s_total_served >= s_cancel_after_bytes &&
        g_cancel_ptr) {
        *g_cancel_ptr = true;
    }
    return (int)take;
}

esp_err_t esp_http_client_close(esp_http_client_handle_t client)
{
    (void)client;
    return ESP_OK;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client)
{
    (void)client;
    return ESP_OK;
}

/* =====================================================================
 * Compile the REAL module under test
 * ===================================================================== */
#include "lamp_ota_download.c"

/* =====================================================================
 * Callback tracking (order-sensitive)
 * ===================================================================== */

static char s_cb_order[128];
static int s_pre_calls, s_post_calls, s_start_calls, s_end_calls, s_verified_calls;

static void cb_append(const char *tok)
{
    strncat(s_cb_order, tok, sizeof(s_cb_order) - strlen(s_cb_order) - 1);
}
static void cb_pre(void)      { s_pre_calls++;      cb_append("pre,"); }
static void cb_post(void)     { s_post_calls++;     cb_append("post,"); }
static void cb_start(void)    { s_start_calls++;    cb_append("dim,"); }
static void cb_end(void)      { s_end_calls++;      cb_append("restore,"); }
static void cb_verified(void) { s_verified_calls++; cb_append("verified,"); }

/* =====================================================================
 * Fixtures
 * ===================================================================== */

#define PAYLOAD_LEN 8192
static uint8_t s_payload[PAYLOAD_LEN];
static char s_payload_sha_hex[65];

void setUp(void)
{
    /* Deterministic pseudo-random payload */
    uint32_t x = 0xC0FFEE01u;
    for (int i = 0; i < PAYLOAD_LEN; i++) {
        x = x * 1664525u + 1013904223u;
        s_payload[i] = (uint8_t)(x >> 24);
    }

    /* Reference digest via the same (FIPS-verified) host SHA-256 */
    mbedtls_sha256_context ctx;
    uint8_t digest[32];
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, s_payload, PAYLOAD_LEN);
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);
    lamp_ota_digest_to_hex(digest, s_payload_sha_hex);

    mock_http_reset();
    g_cancel_ptr = &s_cancel_requested;
    s_partition_missing = false;
    s_mock_partition.size = 1310720;
    s_ota_written_len = 0;
    s_ota_begin_count = s_ota_end_count = s_ota_abort_count = 0;
    s_wifi_ps_calls = 0;
    s_wifi_ps_mode = WIFI_PS_MIN_MODEM;   /* the portal's ambient mode */
    s_wifi_ps_none_seen = false;
    s_event_count = 0;
    s_last_event[0] = '\0';
    memset(s_events, 0, sizeof(s_events));
    g_mock_esp_timer_us = 0;
    s_delay_scale_us_per_ms = 1000;
    s_cb_order[0] = '\0';
    s_pre_calls = s_post_calls = s_start_calls = s_end_calls = s_verified_calls = 0;

    lamp_ota_download_reset_status(NULL);
}

void tearDown(void) {}

static lamp_ota_download_request_t base_request(const char *sha_hex)
{
    lamp_ota_download_request_t req = {
        .url = "https://ota.alurix.io/custom-wifi/1.2.3/firmware.bin",
        .expected_sha256 = sha_hex,
        .expected_size = PAYLOAD_LEN,
        .target_slot = ESP_PARTITION_SUBTYPE_APP_OTA_0,
        .firmware_name = "custom-wifi",
        .pre_download_cb   = cb_pre,
        .post_any_cb       = cb_post,
        .transfer_start_cb = cb_start,
        .transfer_end_cb   = cb_end,
        .on_verified_cb    = cb_verified,
    };
    return req;
}

/* --- Restart-during-cleanup callbacks (race pin, see below) --- */
static esp_err_t s_restart_rc_from_verified;
static esp_err_t s_restart_rc_from_end;

static void cb_verified_then_restart(void)
{
    s_verified_calls++;
    cb_append("verified,");
    /* Terminal state (COMPLETE) is already published here, but the task
     * has not begun cleanup — the exact window the old status-only busy
     * check left open. */
    lamp_ota_download_request_t req2 = base_request(s_payload_sha_hex);
    s_restart_rc_from_verified = lamp_ota_download_start(&req2);
}

static void cb_end_then_restart(void)
{
    s_end_calls++;
    cb_append("restore,");
    /* Mid-cleanup: transfer_end has fired but post_any has not. */
    lamp_ota_download_request_t req2 = base_request(s_payload_sha_hex);
    s_restart_rc_from_end = lamp_ota_download_start(&req2);
}

/* =====================================================================
 * Pure helper tests
 * ===================================================================== */

static void test_sha256_impl_matches_fips_vector(void)
{
    /* FIPS 180-4 vector: SHA-256("abc"), fed in two chunks to prove the
     * accumulate path — this anchors every digest used in this suite. */
    mbedtls_sha256_context ctx;
    uint8_t digest[32];
    mbedtls_sha256_init(&ctx);
    TEST_ASSERT_EQUAL(0, mbedtls_sha256_starts(&ctx, 0));
    TEST_ASSERT_EQUAL(0, mbedtls_sha256_update(&ctx, (const unsigned char *)"a", 1));
    TEST_ASSERT_EQUAL(0, mbedtls_sha256_update(&ctx, (const unsigned char *)"bc", 2));
    TEST_ASSERT_EQUAL(0, mbedtls_sha256_finish(&ctx, digest));
    mbedtls_sha256_free(&ctx);

    char hex[65];
    lamp_ota_digest_to_hex(digest, hex);
    TEST_ASSERT_EQUAL_STRING(
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", hex);
}

static void test_digest_matches_is_case_insensitive(void)
{
    mbedtls_sha256_context ctx;
    uint8_t digest[32];
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, (const unsigned char *)"abc", 3);
    mbedtls_sha256_finish(&ctx, digest);
    mbedtls_sha256_free(&ctx);

    TEST_ASSERT_TRUE(lamp_ota_digest_matches(digest,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    TEST_ASSERT_TRUE(lamp_ota_digest_matches(digest,
        "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD"));
    TEST_ASSERT_FALSE(lamp_ota_digest_matches(digest,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ae"));
    TEST_ASSERT_FALSE(lamp_ota_digest_matches(digest, NULL));
}

static void test_check_size_verdicts(void)
{
    /* Mismatch beats everything; expected 0 or total 0 skips the check */
    TEST_ASSERT_EQUAL(LAMP_OTA_SIZE_OK,        lamp_ota_check_size(1000, 1000, 4096));
    TEST_ASSERT_EQUAL(LAMP_OTA_SIZE_MISMATCH,  lamp_ota_check_size(1001, 1000, 4096));
    TEST_ASSERT_EQUAL(LAMP_OTA_SIZE_OK,        lamp_ota_check_size(1000, 0, 4096));
    TEST_ASSERT_EQUAL(LAMP_OTA_SIZE_OK,        lamp_ota_check_size(0, 1000, 4096));
    TEST_ASSERT_EQUAL(LAMP_OTA_SIZE_TOO_LARGE, lamp_ota_check_size(5000, 0, 4096));
    TEST_ASSERT_EQUAL(LAMP_OTA_SIZE_OK,        lamp_ota_check_size(4096, 4096, 4096));
}

/* =====================================================================
 * Engine tests (synchronous scripted downloads)
 * ===================================================================== */

static void test_download_success_end_to_end(void)
{
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(PAYLOAD_LEN, (int)st.bytes_downloaded);
    TEST_ASSERT_EQUAL(100, st.progress_pct);
    TEST_ASSERT_EQUAL_STRING("custom-wifi", st.firmware_name);

    /* Every byte streamed into the OTA slot, unmodified */
    TEST_ASSERT_EQUAL(PAYLOAD_LEN, (int)s_ota_written_len);
    TEST_ASSERT_EQUAL_MEMORY(s_payload, s_ota_written, PAYLOAD_LEN);
    TEST_ASSERT_EQUAL(1, s_ota_begin_count);
    TEST_ASSERT_EQUAL(1, s_ota_end_count);
    TEST_ASSERT_EQUAL(0, s_ota_abort_count);

    /* Hook contract: dim after AP teardown; verified only on success;
     * restore (transfer_end) BEFORE AP restore (post_any) — reverse
     * order of setup (BUG-18 / D6.2). */
    TEST_ASSERT_EQUAL_STRING("pre,dim,verified,restore,post,", s_cb_order);
    TEST_ASSERT_EQUAL(1, s_verified_calls);
    TEST_ASSERT_EQUAL(1, s_end_calls);

    /* Wi-Fi power save disabled for the transfer, prior mode restored after */
    TEST_ASSERT_TRUE(s_wifi_ps_none_seen);
    TEST_ASSERT_EQUAL(WIFI_PS_MIN_MODEM, s_wifi_ps_mode);
    TEST_ASSERT_EQUAL(2, s_wifi_ps_calls);

    /* Completion event logged */
    TEST_ASSERT_NOT_NULL(strstr(s_last_event, "Download complete and verified"));
}

static void test_download_without_sha_logs_hash_not_verified(void)
{
    /* BUG-273: when no expected SHA-256 is supplied, verification is
     * skipped — the persistent event log must say so instead of the
     * untruthful "Download complete and verified". */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(NULL);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(PAYLOAD_LEN, (int)s_ota_written_len);

    TEST_ASSERT_NOT_NULL(strstr(s_last_event, "Hash NOT verified"));
    TEST_ASSERT_NULL(strstr(s_last_event, "complete and verified"));
}

static void test_download_sha_mismatch_fails_and_still_restores(void)
{
    /* REQ: restore-on-failure — transfer_end_cb MUST fire on the error
     * path too, and on_verified_cb must NOT. */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(
        "0000000000000000000000000000000000000000000000000000000000000000");
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_NOT_NULL(strstr(st.error_msg, "SHA-256 mismatch"));

    TEST_ASSERT_EQUAL(0, s_verified_calls);
    TEST_ASSERT_EQUAL(1, s_start_calls);
    TEST_ASSERT_EQUAL(1, s_end_calls);   /* restore guaranteed on failure */
    TEST_ASSERT_EQUAL(1, s_post_calls);  /* AP restore also guaranteed */
    TEST_ASSERT_EQUAL_STRING("pre,dim,restore,post,", s_cb_order);
}

static void test_download_size_mismatch_rejected_before_flash_write(void)
{
    /* Contract v1: size verification. Content-Length disagreeing with the
     * manifest size is a PERMANENT error, rejected before esp_ota_begin. */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN + 100,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_NOT_NULL(strstr(st.error_msg, "Size mismatch"));
    TEST_ASSERT_EQUAL(0, s_ota_begin_count);
    TEST_ASSERT_EQUAL(0, (int)s_ota_written_len);
    TEST_ASSERT_EQUAL(1, s_end_calls); /* restore fires on this path too */
}

static void test_download_too_large_for_partition_rejected(void)
{
    s_mock_partition.size = PAYLOAD_LEN - 1;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.expected_size = 0; /* isolate the partition-fit check */
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_NOT_NULL(strstr(st.error_msg, "Firmware too large"));
    TEST_ASSERT_EQUAL(0, s_ota_begin_count);
}

static void test_download_http_404_is_permanent_error_not_wedge(void)
{
    /* BUG-254 (UPD-52): a 4xx on the binary URL is permanent — the engine
     * must land in ERROR with a message, not stay in CONNECTING forever
     * (which reads as busy and refuses every future install), and the
     * restore hooks must fire like any other failure. */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 404,
        .content_length = 0,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_NOT_NULL(strstr(st.error_msg, "404"));
    TEST_ASSERT_FALSE(lamp_ota_download_in_progress());
    TEST_ASSERT_EQUAL(0, s_ota_begin_count);
    TEST_ASSERT_EQUAL(0, s_verified_calls);
    TEST_ASSERT_EQUAL(1, s_end_calls);   /* restore on failure */
    TEST_ASSERT_EQUAL(1, s_post_calls);
}

static void test_download_range_resume_keeps_sha_across_sessions(void)
{
    /* Session 1 dies mid-transfer after 5000 bytes; session 2 must carry
     * a Range header for the exact resume offset, and the SHA-256 —
     * accumulated across BOTH sessions without re-hashing — must verify. */
    const size_t cut = 5000;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = cut,
        .end_with_error = true,
    };
    s_sessions[1] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 206,
        .content_length = PAYLOAD_LEN - (int)cut,
        .body = s_payload + cut, .body_len = PAYLOAD_LEN - cut,
    };
    s_session_count = 2;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL_STRING("bytes=5000-", s_sessions[1].range_header);
    TEST_ASSERT_EQUAL(PAYLOAD_LEN, (int)s_ota_written_len);
    TEST_ASSERT_EQUAL_MEMORY(s_payload, s_ota_written, PAYLOAD_LEN);
    TEST_ASSERT_EQUAL(1, s_ota_begin_count);   /* OTA handle survived retry */
    TEST_ASSERT_EQUAL(1, st.retry_count);
    TEST_ASSERT_EQUAL(1, s_verified_calls);
}

static void test_download_restarts_when_server_ignores_range(void)
{
    /* Session 2 answers 200 (not 206): the engine must abort the OTA
     * handle, reset the SHA-256 context, and restart from byte 0 — and
     * still verify cleanly. */
    const size_t cut = 5000;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = cut,
        .end_with_error = true,
    };
    s_sessions[1] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200, /* Range ignored */
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 2;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(1, s_ota_abort_count);   /* stale partial aborted */
    TEST_ASSERT_EQUAL(2, s_ota_begin_count);   /* re-begun from scratch */
    TEST_ASSERT_EQUAL(PAYLOAD_LEN, (int)s_ota_written_len);
    TEST_ASSERT_EQUAL_MEMORY(s_payload, s_ota_written, PAYLOAD_LEN);
    TEST_ASSERT_EQUAL(1, s_verified_calls);
}

static void test_download_cancel_reports_error_and_restores(void)
{
    /* Script exhaustion sets the cancel flag (see mock open()) — the
     * engine must land in ERROR("canceled") with hooks unwound. */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_FAIL, /* transient → retry → exhaustion → cancel */
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_NOT_NULL(strstr(st.error_msg, "canceled"));
    TEST_ASSERT_EQUAL(1, s_end_calls);
    TEST_ASSERT_EQUAL(1, s_post_calls);
    TEST_ASSERT_EQUAL(0, s_verified_calls);
}

static void test_cancel_mid_transfer_stops_within_one_chunk(void)
{
    /* BUG-347 (UPD-62 on the bench): the cancel flag used to be read only
     * between attempts, so cancelling a healthy download let the whole
     * image stream in, verify, and end in "SHA-256 mismatch" or a reboot.
     * The flag must be honoured per chunk: cancelled at 4096 of 8192,
     * nothing past that chunk is written, no verification, no verified
     * callback, restore hooks fire. */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;
    s_cancel_after_bytes = 4096;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_EQUAL_STRING("Download canceled by user.", st.error_msg);
    TEST_ASSERT_EQUAL(4096, (int)s_ota_written_len);   /* the chunk in flight, no more */
    TEST_ASSERT_EQUAL(4096, (int)st.bytes_downloaded);
    TEST_ASSERT_EQUAL(0, s_ota_end_count);
    TEST_ASSERT_EQUAL(1, s_ota_abort_count);
    TEST_ASSERT_EQUAL(0, s_verified_calls);
    TEST_ASSERT_EQUAL(1, s_end_calls);
    TEST_ASSERT_EQUAL(1, s_post_calls);
    TEST_ASSERT_EQUAL_STRING("pre,dim,restore,post,", s_cb_order);
    TEST_ASSERT_FALSE(lamp_ota_download_in_progress());
}

/* BUG-436: the portal fetches the manifest between /api/download/start and
 * lamp_ota_download_start(). A cancel in that window was acknowledged, then
 * start() cleared the flag and the download ran to completion. */
static void test_cancel_before_start_is_honored(void)
{
    lamp_ota_download_reset_status("custom-wifi");
    TEST_ASSERT_FALSE(lamp_ota_download_cancel_pending());
    lamp_ota_download_cancel();
    TEST_ASSERT_TRUE(lamp_ota_download_cancel_pending());

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.honor_prior_cancel = true;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_EQUAL_STRING("Download canceled by user.", st.error_msg);
    TEST_ASSERT_EQUAL(0, s_ota_begin_count);
    TEST_ASSERT_EQUAL(0, (int)s_ota_written_len);
    TEST_ASSERT_EQUAL(0, s_verified_calls);
    /* No hook ran, so the portal's AP was never torn down. */
    TEST_ASSERT_EQUAL_STRING("", s_cb_order);
    TEST_ASSERT_FALSE(lamp_ota_download_in_progress());
}

static void test_reset_status_clears_a_stale_cancel(void)
{
    /* The next attempt after a cancel (the page's Retry goes through
     * reset_status) must run. */
    lamp_ota_download_cancel();
    lamp_ota_download_reset_status("custom-wifi");
    TEST_ASSERT_FALSE(lamp_ota_download_cancel_pending());

    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.honor_prior_cancel = true;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
}

static void test_start_without_honor_clears_an_earlier_cancel(void)
{
    /* custom-wifi only cancels a running download, so a flag raised as one
     * ended must not kill its next install. */
    lamp_ota_download_cancel();

    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_FALSE(lamp_ota_download_cancel_pending());
}

static void test_cancel_during_backoff_does_not_wait_it_out(void)
{
    /* A cancel while the engine sleeps between retries lands promptly:
     * with the mock clock, a full 30 s backoff would advance 30 000 ms;
     * a cancel raised at the start of the wait must end the run in the
     * first 250 ms slice. */
    s_sessions[0] = (mock_http_session_t){ .open_result = ESP_FAIL };
    s_sessions[1] = (mock_http_session_t){ .open_result = ESP_FAIL };
    s_session_count = 2;
    /* Exhaustion injects the cancel at the 3rd open(); the loop then
     * reaches its backoff-with-cancel path. Measure the clock. */
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_NOT_NULL(strstr(st.error_msg, "canceled"));
    /* Two full backoffs (3 s + 6 s) happened before the cancel; the third
     * open() raised it and the loop reported it without a third wait. */
    TEST_ASSERT_EQUAL(9000, (int)(g_mock_esp_timer_us / 1000));
}

static void test_download_restores_caller_power_save_mode(void)
{
    /* The engine must restore the CALLER'S pre-download PS mode, not
     * hardcode the portal's MIN_MODEM (runtime firmwares may differ). */
    s_wifi_ps_mode = WIFI_PS_MAX_MODEM;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_TRUE(s_wifi_ps_none_seen);
    TEST_ASSERT_EQUAL(WIFI_PS_MAX_MODEM, s_wifi_ps_mode);
}

static void test_restart_refused_until_cleanup_finishes(void)
{
    /* Race pin: after the task publishes COMPLETE/ERROR but before its
     * cleanup callbacks finish, a second start() must be refused with
     * ESP_ERR_INVALID_STATE — and the first task's end callbacks must
     * still fire exactly once, in order.  Once the task has fully
     * unwound, a new download starts normally. */
    s_restart_rc_from_verified = 12345;
    s_restart_rc_from_end = 12345;

    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.on_verified_cb  = cb_verified_then_restart;
    req.transfer_end_cb = cb_end_then_restart;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    /* Both in-window restart attempts refused */
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_restart_rc_from_verified);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_restart_rc_from_end);

    /* First task's callbacks fired exactly once each, in order —
     * the refused restarts did not clobber s_request or the flags */
    TEST_ASSERT_EQUAL(1, s_verified_calls);
    TEST_ASSERT_EQUAL(1, s_end_calls);
    TEST_ASSERT_EQUAL(1, s_post_calls);
    TEST_ASSERT_EQUAL_STRING("pre,dim,verified,restore,post,", s_cb_order);

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL_STRING("custom-wifi", st.firmware_name); /* not req2's */

    /* Task fully unwound — a fresh start now succeeds */
    mock_http_reset();
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;
    s_cb_order[0] = '\0';
    s_pre_calls = s_post_calls = s_start_calls = s_end_calls = s_verified_calls = 0;

    lamp_ota_download_request_t req2 = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req2));
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL_STRING("pre,dim,verified,restore,post,", s_cb_order);
}

/* =====================================================================
 * BUG-344 — retry causes reach the persistent log and the status document
 * ===================================================================== */

static void test_retry_causes_are_logged_with_offset(void)
{
    /* Three 503s, then the whole body: retries 1–3 must each land in the
     * event log with the cause and the byte offset, and the status
     * document must carry the latest cause. Before BUG-344 the log said
     * only "Starting download" and the API only retry_count. */
    for (int i = 0; i < 3; i++) {
        s_sessions[i] = (mock_http_session_t){
            .open_result = ESP_OK, .status_code = 503, .content_length = 0,
        };
    }
    s_sessions[3] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 4;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(3, st.retry_count);
    TEST_ASSERT_EQUAL_STRING("HTTP 503", st.retry_cause);

    TEST_ASSERT_EQUAL(1, events_containing("Retry 1: HTTP 503 (0/0 bytes)"));
    TEST_ASSERT_EQUAL(1, events_containing("Retry 2: HTTP 503 (0/0 bytes)"));
    TEST_ASSERT_EQUAL(1, events_containing("Retry 3: HTTP 503 (0/0 bytes)"));
}

static void test_retry_cause_names_read_errors_and_early_close_with_offset(void)
{
    /* A mid-body read error and an early close each name their offset —
     * the difference between "stalled at 0 %" and "stalled at 60 %" that
     * BUG-344 exists to make visible. */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = 3000, .end_with_error = true,
    };
    s_sessions[1] = (mock_http_session_t){           /* resume, closes early */
        .open_result = ESP_OK, .status_code = 206,
        .content_length = PAYLOAD_LEN - 3000,
        .body = s_payload + 3000, .body_len = 2000,
    };
    s_sessions[2] = (mock_http_session_t){           /* resume, finishes */
        .open_result = ESP_OK, .status_code = 206,
        .content_length = PAYLOAD_LEN - 5000,
        .body = s_payload + 5000, .body_len = PAYLOAD_LEN - 5000,
    };
    s_session_count = 3;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(1, events_containing("Retry 1: read error at 3000 (3000/8192 bytes)"));
    TEST_ASSERT_EQUAL(1, events_containing("Retry 2: closed early at 5000/8192 (5000/8192 bytes)"));
}

static void test_retry_log_cadence_is_first_three_then_every_tenth(void)
{
    /* Fifteen retries, each after real progress (so no give-up): the log
     * carries retries 1, 2, 3 and 10 — never 4–9 or 11–15. A 400-retry
     * weak-signal transfer must not fill the 16 KB log with retry lines. */
    const size_t step = 512;                     /* 16 sessions × 512 = 8192 */
    for (int i = 0; i < 16; i++) {
        s_sessions[i] = (mock_http_session_t){
            .open_result = ESP_OK,
            .status_code = (i == 0) ? 200 : 206,
            .content_length = (int)(PAYLOAD_LEN - i * step),
            .body = s_payload + i * step, .body_len = step,
            .end_with_error = (i < 15),          /* last one ends cleanly */
        };
    }
    s_session_count = 16;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(15, st.retry_count);
    TEST_ASSERT_EQUAL(1, s_verified_calls);

    TEST_ASSERT_EQUAL(1, events_containing("Retry 1:"));
    TEST_ASSERT_EQUAL(1, events_containing("Retry 2:"));
    TEST_ASSERT_EQUAL(1, events_containing("Retry 3:"));
    TEST_ASSERT_EQUAL(0, events_containing("Retry 4:"));
    TEST_ASSERT_EQUAL(0, events_containing("Retry 9:"));
    TEST_ASSERT_EQUAL(1, events_containing("Retry 10:"));
    TEST_ASSERT_EQUAL(0, events_containing("Retry 11:"));
    TEST_ASSERT_EQUAL(0, events_containing("Retry 15:"));
    TEST_ASSERT_EQUAL(4, events_containing("Retry "));
}

/* =====================================================================
 * BUG-356 — give up after LAMP_OTA_DL_GIVE_UP_MS without a byte
 * ===================================================================== */

static void test_give_up_after_three_minutes_without_progress(void)
{
    /* A CDN that never answers. The backoff sleeps sum past the window
     * (3+6+12+24+30+30+30+30+30 s = 195 s ≥ 180 s) at the tenth loop
     * iteration; before BUG-356 this loop ran until a power cycle with
     * the LEDs capped to 20 %. */
    s_open_fails_forever = true;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_EQUAL_STRING("No progress for 3 min after 10 attempts: "
                             "connect failed: failed (-1).", st.error_msg);
    TEST_ASSERT_EQUAL_STRING("connect failed: failed (-1)", st.retry_cause);
    TEST_ASSERT_EQUAL(10, s_open_calls);
    TEST_ASSERT_FALSE(s_cancel_requested);      /* the engine ended it, not the shim */
    TEST_ASSERT_FALSE(lamp_ota_download_in_progress());

    /* Restore hooks fire like any other failure — the LED cap comes off. */
    TEST_ASSERT_EQUAL(1, s_start_calls);
    TEST_ASSERT_EQUAL(1, s_end_calls);
    TEST_ASSERT_EQUAL(1, s_post_calls);
    TEST_ASSERT_EQUAL(0, s_verified_calls);
    TEST_ASSERT_EQUAL_STRING("pre,dim,restore,post,", s_cb_order);
    TEST_ASSERT_EQUAL(WIFI_PS_MIN_MODEM, s_wifi_ps_mode);

    /* The give-up itself is a logged download error; the retry lines
     * stopped at the cadence (1–3), so the log is not flooded. */
    TEST_ASSERT_EQUAL(1, events_containing("Download error: No progress for 3 min"));
    TEST_ASSERT_EQUAL(3, events_containing("Retry "));
}

static void test_give_up_clock_resets_on_every_byte(void)
{
    /* Attempts are not counted, only time without a byte: with each
     * backoff standing in for 100 s of wall-clock, 15 retries span
     * 1500 s — far past the window — yet every session delivers bytes,
     * so the clock keeps resetting and the transfer completes. This is
     * the weak-signal case the window must never punish. */
    s_delay_scale_us_per_ms = 100000000LL / BACKOFF_INIT_MS;   /* 3 s → 100 s */
    const size_t step = 512;
    for (int i = 0; i < 16; i++) {
        s_sessions[i] = (mock_http_session_t){
            .open_result = ESP_OK,
            .status_code = (i == 0) ? 200 : 206,
            .content_length = (int)(PAYLOAD_LEN - i * step),
            .body = s_payload + i * step, .body_len = step,
            .end_with_error = (i < 15),
        };
    }
    s_session_count = 16;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(15, st.retry_count);
    TEST_ASSERT_TRUE_MESSAGE(g_mock_esp_timer_us > 1000LL * 1000 * 1000,
        "the scripted run must have spanned well over the window");
    TEST_ASSERT_EQUAL(0, events_containing("No progress"));
}

static void test_give_up_fires_when_progress_stops_late(void)
{
    /* Progress at first, then a dead link: the window counts from the
     * LAST byte, not from install start. Session 1 delivers half, every
     * open() after it fails. */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = 4096, .end_with_error = true,
    };
    s_session_count = 1;
    /* Spend most of the window before the first byte arrives: the clock
     * must restart at that byte, so this alone cannot trip it. */
    g_mock_esp_timer_us = 0;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    /* Once session 0 is consumed the script is exhausted and every later
     * open() fails. Exhaustion normally injects a cancel as a safety net;
     * disabled here so the engine's own give-up is what ends the run. */
    g_cancel_ptr = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_NOT_NULL(strstr(st.error_msg, "No progress for 3 min after"));
    TEST_ASSERT_NOT_NULL(strstr(st.error_msg, "connect failed"));
    TEST_ASSERT_EQUAL(4096, (int)st.bytes_downloaded);   /* the half that arrived stays counted */
    TEST_ASSERT_EQUAL(1, s_end_calls);
    TEST_ASSERT_EQUAL(1, events_containing("Retry 1: read error at 4096 (4096/8192 bytes)"));
    TEST_ASSERT_EQUAL(1, events_containing("Retry 2: connect failed: failed (-1) (4096/8192 bytes)"));
}

static void test_download_null_hooks_are_allowed(void)
{
    /* The portal passes NULL for the BUG-18 hooks (no lit LEDs during
     * setup) and historically had no on_verified — all optional. */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.pre_download_cb = NULL;
    req.post_any_cb = NULL;
    req.transfer_start_cb = NULL;
    req.transfer_end_cb = NULL;
    req.on_verified_cb = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL_STRING("", s_cb_order);
}

static void test_start_rejects_invalid_args(void)
{
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, lamp_ota_download_start(NULL));
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.url = NULL;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, lamp_ota_download_start(&req));
}

static void test_reset_status_returns_to_idle(void)
{
    lamp_ota_download_reset_status("zigbee");
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_IDLE, st.state);
    TEST_ASSERT_EQUAL_STRING("zigbee", st.firmware_name);
    TEST_ASSERT_EQUAL(0, (int)st.bytes_downloaded);
    TEST_ASSERT_FALSE(lamp_ota_download_in_progress());
}

/* =====================================================================
 * BUG-346 — pre-start failures reach the status document
 * ===================================================================== */

static void test_report_failure_publishes_error_from_idle(void)
{
    /* The portal's manifest fetch failed before any transfer existed:
     * the page polling /api/download/status must see state error + the
     * reason, and the event log must carry the same line. */
    lamp_ota_download_reset_status("zigbee");
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_report_failure(
        "Couldn't fetch the firmware list: %s", "HTTP 404"));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_EQUAL_STRING("Couldn't fetch the firmware list: HTTP 404",
                             st.error_msg);
    TEST_ASSERT_EQUAL_STRING("zigbee", st.firmware_name); /* name survives */
    TEST_ASSERT_FALSE(lamp_ota_download_in_progress());
    TEST_ASSERT_EQUAL(1, events_containing(
        "Download error: Couldn't fetch the firmware list: HTTP 404"));

    /* A retry through reset_status (what /api/download/start does before
     * spawning its task) clears the published error. */
    lamp_ota_download_reset_status("zigbee");
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_IDLE, st.state);
    TEST_ASSERT_EQUAL_STRING("", st.error_msg);
}

static void test_report_failure_rejects_null_format(void)
{
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      lamp_ota_download_report_failure(NULL));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_IDLE, st.state);
}

static void test_report_failure_truncates_long_message(void)
{
    char big[300];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_report_failure("%s", big));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_EQUAL(sizeof(st.error_msg) - 1, strlen(st.error_msg));
}

/* Report attempts made from inside the task's own callbacks: a running
 * transfer owns the status, so every one of them must be refused and the
 * transfer's own outcome must stand. */
static esp_err_t s_report_rc_from_start;
static esp_err_t s_report_rc_from_verified;
static esp_err_t s_report_rc_from_end;

static void cb_start_then_report(void)
{
    s_start_calls++;
    cb_append("dim,");
    /* Mid-transfer: state is CONNECTING here. */
    s_report_rc_from_start = lamp_ota_download_report_failure("bystander");
}

static void cb_verified_then_report(void)
{
    s_verified_calls++;
    cb_append("verified,");
    /* Terminal COMPLETE published, cleanup not yet run — the window the
     * s_task_active guard exists for. */
    s_report_rc_from_verified = lamp_ota_download_report_failure("bystander");
}

static void cb_end_then_report(void)
{
    s_end_calls++;
    cb_append("restore,");
    s_report_rc_from_end = lamp_ota_download_report_failure("bystander");
}

static void test_report_failure_refused_while_transfer_owns_status(void)
{
    s_report_rc_from_start = s_report_rc_from_verified =
        s_report_rc_from_end = 12345;

    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.transfer_start_cb = cb_start_then_report;
    req.on_verified_cb    = cb_verified_then_report;
    req.transfer_end_cb   = cb_end_then_report;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_report_rc_from_start);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_report_rc_from_verified);
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_STATE, s_report_rc_from_end);

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL_STRING("", st.error_msg);
    TEST_ASSERT_EQUAL(0, events_containing("bystander"));
    TEST_ASSERT_EQUAL_STRING("pre,dim,verified,restore,post,", s_cb_order);

    /* Task fully unwound — a report is accepted again, and a fresh
     * start() then overwrites it as usual. */
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_report_failure("late"));
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_EQUAL_STRING("late", st.error_msg);
}

static void test_report_failure_does_not_touch_a_real_error(void)
{
    /* After a transfer ended in its own ERROR (task unwound), a later
     * report is allowed — the caller is the one deciding what to show —
     * but it must not fire from IDLE-looking states it does not own. */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 404, .content_length = 0,
    };
    s_session_count = 1;
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_ERROR, st.state);
    TEST_ASSERT_EQUAL_STRING("HTTP 404 fetching firmware.", st.error_msg);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_report_failure("after"));
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL_STRING("after", st.error_msg);
}

/* =====================================================================
 * BUG-263: progress lines and If-Range on resume
 * ===================================================================== */

static void run_full_download_ok(const char *etag)
{
    mock_http_reset();
    g_cancel_ptr = &s_cancel_requested;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN, .etag = etag,
    };
    s_session_count = 1;
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
}

/* A three-chunk body (12288 bytes → 33 %, 66 %, 100 %) that never lands on
 * a multiple of 25: exactly the shape the old `pct % 25 == 0` test missed.
 * No SHA-256 on the request, so any bytes will do. */
#define THIRDS_LEN (3 * 4096)
static uint8_t s_thirds[THIRDS_LEN];

static void run_thirds_download_ok(void)
{
    mock_http_reset();
    g_cancel_ptr = &s_cancel_requested;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = THIRDS_LEN,
        .body = s_thirds, .body_len = THIRDS_LEN,
    };
    s_session_count = 1;
    lamp_ota_download_request_t req = base_request(NULL);
    req.expected_size = THIRDS_LEN;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
}

static void test_progress_lines_fire_on_crossing_each_quarter(void)
{
    /* 33 % crosses the first quarter, 66 % the second. The old test logged
     * nothing at all for this body. 75 % is crossed by the chunk that also
     * reaches 100 %, and 100 % belongs to the completion line, so the
     * highest quarter reached by a chunk is what gets logged. */
    run_thirds_download_ok();
    TEST_ASSERT_EQUAL(1, events_containing("Download progress: 25%"));
    TEST_ASSERT_EQUAL(1, events_containing("Download progress: 50%"));
    TEST_ASSERT_EQUAL(0, events_containing("Download progress: 75%"));
    TEST_ASSERT_EQUAL(0, events_containing("Download progress: 100%"));
}

static void test_progress_lines_log_the_highest_quarter_crossed_once(void)
{
    /* A resume that jumps straight past a quarter logs the quarter it
     * reached, once, and never one it skipped. Session 1 serves 1000 bytes
     * (12 %) and dies; session 2 serves the rest, whose first chunk lands
     * at 5096/8192 = 62 % — past 25 and 50 in one step. */
    const size_t cut = 1000;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200, .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = cut, .end_with_error = true,
    };
    s_sessions[1] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 206,
        .content_length = PAYLOAD_LEN - (int)cut,
        .body = s_payload + cut, .body_len = PAYLOAD_LEN - cut,
    };
    s_session_count = 2;
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(0, events_containing("Download progress: 25%"));
    TEST_ASSERT_EQUAL(1, events_containing("Download progress: 50%"));
    TEST_ASSERT_EQUAL(0, events_containing("Download progress: 75%"));
    TEST_ASSERT_EQUAL(1, events_containing("Download progress:"));
}

static void test_progress_lines_repeat_on_the_next_download(void)
{
    /* BUG-263 (1): the function-static last_logged_pct never reset, so a
     * second download ending on the same pct skipped its lines. Two
     * back-to-back downloads must each log their own quarters. */
    run_thirds_download_ok();
    lamp_ota_download_reset_status(NULL);
    run_thirds_download_ok();
    TEST_ASSERT_EQUAL(2, events_containing("Download progress: 25%"));
    TEST_ASSERT_EQUAL(2, events_containing("Download progress: 50%"));
}

static void script_cut_then_resume(const char *etag1, int status2, const char *etag2)
{
    const size_t cut = 5000;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200, .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = cut, .end_with_error = true, .etag = etag1,
    };
    if (status2 == 206) {
        s_sessions[1] = (mock_http_session_t){
            .open_result = ESP_OK, .status_code = 206,
            .content_length = PAYLOAD_LEN - (int)cut,
            .body = s_payload + cut, .body_len = PAYLOAD_LEN - cut, .etag = etag2,
        };
    } else {
        s_sessions[1] = (mock_http_session_t){
            .open_result = ESP_OK, .status_code = 200, .content_length = PAYLOAD_LEN,
            .body = s_payload, .body_len = PAYLOAD_LEN, .etag = etag2,
        };
    }
    s_session_count = 2;
}

static void test_resume_sends_if_range_with_the_bodys_etag(void)
{
    script_cut_then_resume("\"abc123\"", 206, "\"abc123\"");
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL_STRING("", s_sessions[0].if_range_header);   /* first request: nothing to bind to */
    TEST_ASSERT_EQUAL_STRING("bytes=5000-", s_sessions[1].range_header);
    TEST_ASSERT_EQUAL_STRING("\"abc123\"", s_sessions[1].if_range_header);
    TEST_ASSERT_EQUAL_MEMORY(s_payload, s_ota_written, PAYLOAD_LEN);
}

static void test_resume_without_an_etag_sends_no_if_range(void)
{
    /* A server that sends no ETag gets exactly today's request. */
    script_cut_then_resume(NULL, 206, NULL);
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    TEST_ASSERT_EQUAL_STRING("bytes=5000-", s_sessions[1].range_header);
    TEST_ASSERT_EQUAL_STRING("", s_sessions[1].if_range_header);
}

static void test_weak_etag_is_never_sent_as_if_range(void)
{
    /* RFC 7233 §3.2: a weak validator must not be used in If-Range. */
    script_cut_then_resume("W/\"abc123\"", 206, NULL);
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    TEST_ASSERT_EQUAL_STRING("", s_sessions[1].if_range_header);
}

static void test_changed_binary_answers_200_and_the_engine_restarts_on_the_new_etag(void)
{
    /* The If-Range mismatch case: the server's body changed under the
     * retry, so it answers the Range request with 200 + the new body. The
     * engine restarts from scratch (existing behaviour), and a LATER resume
     * must carry the NEW etag, not the one the restart discarded. */
    const size_t cut = 5000;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200, .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = cut, .end_with_error = true, .etag = "\"old\"",
    };
    s_sessions[1] = (mock_http_session_t){   /* If-Range "old" mismatched → 200 */
        .open_result = ESP_OK, .status_code = 200, .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = cut, .end_with_error = true, .etag = "\"new\"",
    };
    s_sessions[2] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 206,
        .content_length = PAYLOAD_LEN - (int)cut,
        .body = s_payload + cut, .body_len = PAYLOAD_LEN - cut, .etag = "\"new\"",
    };
    s_session_count = 3;
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL_STRING("\"old\"", s_sessions[1].if_range_header);
    TEST_ASSERT_EQUAL_STRING("\"new\"", s_sessions[2].if_range_header);
    TEST_ASSERT_EQUAL(1, s_ota_abort_count);   /* the restart aborted the stale partial */
    TEST_ASSERT_EQUAL(2, s_ota_begin_count);
    TEST_ASSERT_EQUAL_MEMORY(s_payload, s_ota_written, PAYLOAD_LEN);
}

static void test_etag_from_an_error_response_does_not_bind_the_retry(void)
{
    /* A CDN 503 page carries its own ETag. Adopting it would make the next
     * Range request an If-Range mismatch against the real body — a needless
     * restart. Only a 200's ETag is the body's validator. */
    const size_t cut = 5000;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 503, .content_length = 0, .etag = "\"errpage\"",
    };
    s_sessions[1] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200, .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = cut, .end_with_error = true,   /* no ETag */
    };
    s_sessions[2] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 206,
        .content_length = PAYLOAD_LEN - (int)cut,
        .body = s_payload + cut, .body_len = PAYLOAD_LEN - cut,
    };
    s_session_count = 3;
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL_STRING("", s_sessions[2].if_range_header);
}

static void test_etag_does_not_leak_into_the_next_download(void)
{
    run_full_download_ok("\"first-body\"");
    lamp_ota_download_reset_status(NULL);
    mock_http_reset();
    g_cancel_ptr = &s_cancel_requested;
    script_cut_then_resume(NULL, 206, NULL);   /* second body: no ETag at all */
    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL_STRING("", s_sessions[1].if_range_header);
}

static void test_note_header_accepts_only_strong_etags_that_fit(void)
{
    s_etag_pending[0] = '\0';
    lamp_ota_note_header("etag", "\"case-insensitive\"");
    TEST_ASSERT_EQUAL_STRING("\"case-insensitive\"", s_etag_pending);
    s_etag_pending[0] = '\0';
    lamp_ota_note_header("Content-Type", "\"not-an-etag\"");
    TEST_ASSERT_EQUAL_STRING("", s_etag_pending);
    lamp_ota_note_header("ETag", "W/\"weak\"");
    TEST_ASSERT_EQUAL_STRING("", s_etag_pending);
    char huge[ETAG_MAX + 8];
    memset(huge, 'x', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = '\0';
    lamp_ota_note_header("ETag", huge);
    TEST_ASSERT_EQUAL_STRING("", s_etag_pending);
    lamp_ota_note_header(NULL, "x");
    lamp_ota_note_header("ETag", NULL);
    TEST_ASSERT_EQUAL_STRING("", s_etag_pending);
}

/* =====================================================================
 * SH-09 & SH-10: task ownership guards and missing Content-Length retry
 * ===================================================================== */

static bool s_in_progress_during_pre_cb = false;
static lamp_ota_dl_state_t s_state_during_pre_cb = LAMP_OTA_DL_IDLE;
static bool s_in_progress_during_post_cb = false;
static lamp_ota_dl_state_t s_state_after_reset_in_post_cb = LAMP_OTA_DL_IDLE;

static void pre_cb_check_in_progress(void)
{
    s_in_progress_during_pre_cb = lamp_ota_download_in_progress();
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    s_state_during_pre_cb = st.state;
}

static void post_cb_check_in_progress_and_reset(void)
{
    s_in_progress_during_post_cb = lamp_ota_download_in_progress();
    /* Attempting to reset status while s_task_active is still true must be ignored */
    lamp_ota_download_reset_status("clobber");
    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    s_state_after_reset_in_post_cb = st.state;
}

static void test_in_progress_true_across_pre_and_post_hooks_and_blocks_reset(void)
{
    s_in_progress_during_pre_cb = false;
    s_in_progress_during_post_cb = false;
    s_state_after_reset_in_post_cb = LAMP_OTA_DL_IDLE;

    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.pre_download_cb = pre_cb_check_in_progress;
    req.post_any_cb = post_cb_check_in_progress_and_reset;

    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));
    TEST_ASSERT_TRUE_MESSAGE(s_in_progress_during_pre_cb,
        "lamp_ota_download_in_progress() returned false inside pre_download_cb");
    TEST_ASSERT_EQUAL_MESSAGE(LAMP_OTA_DL_CONNECTING, s_state_during_pre_cb,
        "status read IDLE while the portal's pre-download hook ran");
    TEST_ASSERT_TRUE_MESSAGE(s_in_progress_during_post_cb,
        "lamp_ota_download_in_progress() returned false inside post_any_cb");
    TEST_ASSERT_EQUAL_MESSAGE(LAMP_OTA_DL_COMPLETE, s_state_after_reset_in_post_cb,
        "lamp_ota_download_reset_status() clobbered status while task was active");
    TEST_ASSERT_FALSE(lamp_ota_download_in_progress());
}

static void test_missing_content_length_early_eof_retries_with_range(void)
{
    /* SH-10: When Content-Length is absent (fetch_headers() reports 0 for a
     * chunked or close-delimited body) and the stream closes early at 4096 of
     * PAYLOAD_LEN bytes, the engine must treat it as a transient drop (retry
     * with Range), not a completed transfer. */
    const size_t cut = 4096;
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = 0,
        .body = s_payload, .body_len = cut,
    };
    s_sessions[1] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 206,
        .content_length = (int)(PAYLOAD_LEN - cut),
        .body = s_payload + cut, .body_len = PAYLOAD_LEN - cut,
    };
    s_session_count = 2;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.expected_size = PAYLOAD_LEN;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(PAYLOAD_LEN, (int)s_ota_written_len);
    TEST_ASSERT_EQUAL_STRING("bytes=4096-", s_sessions[1].range_header);
}

static void test_missing_content_length_full_body_completes_without_retry(void)
{
    /* SH-10 regression guard: a body without Content-Length that ends at
     * exactly the manifest's size is complete. (The audit fix first also
     * required esp_http_client_is_complete_data_received(), which ESP-IDF
     * answers false for every close-delimited body — a good download would
     * then have retried with Range past its end and died on HTTP 416.) */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = 0,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 1;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.expected_size = PAYLOAD_LEN;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(0, st.retry_count);
    TEST_ASSERT_EQUAL(1, s_session_cur + 1);
    TEST_ASSERT_EQUAL(PAYLOAD_LEN, (int)s_ota_written_len);
}

static void test_empty_body_is_retried_not_flashed(void)
{
    /* SH-10: a 200 with no body is never firmware. With no size to compare
     * against it used to fall straight through to esp_ota_end(). */
    s_sessions[0] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = 0, .body = s_payload, .body_len = 0,
    };
    s_sessions[1] = (mock_http_session_t){
        .open_result = ESP_OK, .status_code = 200,
        .content_length = PAYLOAD_LEN,
        .body = s_payload, .body_len = PAYLOAD_LEN,
    };
    s_session_count = 2;

    lamp_ota_download_request_t req = base_request(s_payload_sha_hex);
    req.expected_size = 0;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_ota_download_start(&req));

    lamp_ota_dl_status_t st;
    lamp_ota_download_get_status(&st);
    TEST_ASSERT_EQUAL(LAMP_OTA_DL_COMPLETE, st.state);
    TEST_ASSERT_EQUAL(1, st.retry_count);
    TEST_ASSERT_EQUAL(PAYLOAD_LEN, (int)s_ota_written_len);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_sha256_impl_matches_fips_vector);
    RUN_TEST(test_digest_matches_is_case_insensitive);
    RUN_TEST(test_check_size_verdicts);
    RUN_TEST(test_download_success_end_to_end);
    RUN_TEST(test_download_without_sha_logs_hash_not_verified);
    RUN_TEST(test_download_sha_mismatch_fails_and_still_restores);
    RUN_TEST(test_download_size_mismatch_rejected_before_flash_write);
    RUN_TEST(test_download_too_large_for_partition_rejected);
    RUN_TEST(test_download_http_404_is_permanent_error_not_wedge);
    RUN_TEST(test_download_range_resume_keeps_sha_across_sessions);
    RUN_TEST(test_download_restarts_when_server_ignores_range);
    RUN_TEST(test_download_cancel_reports_error_and_restores);
    RUN_TEST(test_cancel_mid_transfer_stops_within_one_chunk);
    RUN_TEST(test_cancel_before_start_is_honored);
    RUN_TEST(test_reset_status_clears_a_stale_cancel);
    RUN_TEST(test_start_without_honor_clears_an_earlier_cancel);
    RUN_TEST(test_cancel_during_backoff_does_not_wait_it_out);
    RUN_TEST(test_download_restores_caller_power_save_mode);
    RUN_TEST(test_restart_refused_until_cleanup_finishes);
    RUN_TEST(test_retry_causes_are_logged_with_offset);
    RUN_TEST(test_retry_cause_names_read_errors_and_early_close_with_offset);
    RUN_TEST(test_retry_log_cadence_is_first_three_then_every_tenth);
    RUN_TEST(test_give_up_after_three_minutes_without_progress);
    RUN_TEST(test_give_up_clock_resets_on_every_byte);
    RUN_TEST(test_give_up_fires_when_progress_stops_late);
    RUN_TEST(test_download_null_hooks_are_allowed);
    RUN_TEST(test_start_rejects_invalid_args);
    RUN_TEST(test_reset_status_returns_to_idle);
    RUN_TEST(test_report_failure_publishes_error_from_idle);
    RUN_TEST(test_report_failure_rejects_null_format);
    RUN_TEST(test_report_failure_truncates_long_message);
    RUN_TEST(test_report_failure_refused_while_transfer_owns_status);
    RUN_TEST(test_report_failure_does_not_touch_a_real_error);

    /* BUG-263 */
    RUN_TEST(test_progress_lines_fire_on_crossing_each_quarter);
    RUN_TEST(test_progress_lines_log_the_highest_quarter_crossed_once);
    RUN_TEST(test_progress_lines_repeat_on_the_next_download);
    RUN_TEST(test_resume_sends_if_range_with_the_bodys_etag);
    RUN_TEST(test_resume_without_an_etag_sends_no_if_range);
    RUN_TEST(test_weak_etag_is_never_sent_as_if_range);
    RUN_TEST(test_changed_binary_answers_200_and_the_engine_restarts_on_the_new_etag);
    RUN_TEST(test_etag_from_an_error_response_does_not_bind_the_retry);
    RUN_TEST(test_etag_does_not_leak_into_the_next_download);
    RUN_TEST(test_note_header_accepts_only_strong_etags_that_fit);
    RUN_TEST(test_in_progress_true_across_pre_and_post_hooks_and_blocks_reset);
    RUN_TEST(test_missing_content_length_early_eof_retries_with_range);
    RUN_TEST(test_missing_content_length_full_body_completes_without_retry);
    RUN_TEST(test_empty_body_is_retried_not_flashed);
    return UNITY_END();
}
