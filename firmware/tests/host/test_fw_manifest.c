// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared Firmware Manifest Unit Tests
 *
 * BUG-250: manifest fetch/parse extracted from the setup portal into
 * firmware/shared/src/lamp_fw_manifest.c. Portal contract v1 (D5.1,
 * docs/ota-architecture.md §3.1) is frozen into shipped devices, so these
 * tests pin its schema handling: up to 4 entries of
 * {name, version, slot, url, sha256, size}, total ≤ 4 KB, identity
 * headers (D5.4) on every fetch.
 *
 * Follows the test_wifi_reconnect.c pattern: shims first, then the REAL
 * module is compiled in via #include so the shipped logic is what runs.
 */
#include "unity.h"
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_http_client.h"

/* =====================================================================
 * Shims
 * ===================================================================== */

/* ---- esp_efuse_mac_get_default: fixed MAC for header checks ---- */
static esp_err_t esp_efuse_mac_get_default(uint8_t *mac)
{
    const uint8_t fixed[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    memcpy(mac, fixed, 6);
    return ESP_OK;
}

__attribute__((unused)) static const char *esp_err_to_name(esp_err_t e)
{
    (void)e;
    return "ERR";
}

/* ---- Scriptable esp_http_client mock ---- */
static int mock_http_status = 200;
static const char *mock_http_body = "";
static size_t mock_http_body_len = 0;
static size_t mock_http_served = 0;
static bool mock_http_open_fails = false;
static bool mock_http_init_fails = false;
static bool mock_http_read_fails = false;
/* Content-Length fetch_headers() reports; -1 = the body's real length. */
static int mock_http_content_length = -1;
static int mock_http_cleanup_count = 0;

/* Response Date header served by the mock (NULL = no Date header), plus
 * the event handler captured from the client config — the runtime fetch
 * registers one to read the Date header (clock anchor, BUG-11). */
static const char *mock_http_date = NULL;
static http_event_handle_cb mock_event_cb = NULL;
static void *mock_event_user_data = NULL;

#define MAX_MOCK_HEADERS 8
static char mock_header_keys[MAX_MOCK_HEADERS][32];
static char mock_header_vals[MAX_MOCK_HEADERS][64];
static int mock_header_count = 0;

static void mock_http_reset(void)
{
    mock_http_status = 200;
    mock_http_body = "";
    mock_http_body_len = 0;
    mock_http_served = 0;
    mock_http_open_fails = false;
    mock_http_init_fails = false;
    mock_http_read_fails = false;
    mock_http_content_length = -1;
    mock_http_cleanup_count = 0;
    mock_header_count = 0;
    memset(mock_header_keys, 0, sizeof(mock_header_keys));
    memset(mock_header_vals, 0, sizeof(mock_header_vals));
    mock_http_date = NULL;
    mock_event_cb = NULL;
    mock_event_user_data = NULL;
}

static const char *mock_header_get(const char *key)
{
    for (int i = 0; i < mock_header_count; i++) {
        if (strcmp(mock_header_keys[i], key) == 0) return mock_header_vals[i];
    }
    return NULL;
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *config)
{
    if (mock_http_init_fails) return NULL;
    mock_event_cb = config ? config->event_handler : NULL;
    mock_event_user_data = config ? config->user_data : NULL;
    return (esp_http_client_handle_t)1;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t client,
                                     const char *key, const char *value)
{
    (void)client;
    if (mock_header_count < MAX_MOCK_HEADERS) {
        snprintf(mock_header_keys[mock_header_count],
                 sizeof(mock_header_keys[0]), "%s", key);
        snprintf(mock_header_vals[mock_header_count],
                 sizeof(mock_header_vals[0]), "%s", value);
        mock_header_count++;
    }
    return ESP_OK;
}

esp_err_t esp_http_client_open(esp_http_client_handle_t client, int write_len)
{
    (void)client; (void)write_len;
    return mock_http_open_fails ? ESP_FAIL : ESP_OK;
}

int esp_http_client_fetch_headers(esp_http_client_handle_t client)
{
    /* Deliver the response Date header through the registered event
     * handler, the way the real client does during header parsing. */
    if (mock_event_cb != NULL && mock_http_date != NULL) {
        char key[8] = "Date";
        char val[64];
        snprintf(val, sizeof(val), "%s", mock_http_date);
        esp_http_client_event_t evt = {
            .event_id = HTTP_EVENT_ON_HEADER,
            .client = client,
            .user_data = mock_event_user_data,
            .header_key = key,
            .header_value = val,
        };
        mock_event_cb(&evt);
    }
    return (mock_http_content_length >= 0) ? mock_http_content_length
                                           : (int)mock_http_body_len;
}

int esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    (void)client;
    return mock_http_status;
}

int esp_http_client_read(esp_http_client_handle_t client, char *buffer, int len)
{
    (void)client;
    if (mock_http_read_fails) return -1;
    size_t remaining = mock_http_body_len - mock_http_served;
    if (remaining == 0) return 0;
    size_t take = ((size_t)len < remaining) ? (size_t)len : remaining;
    memcpy(buffer, mock_http_body + mock_http_served, take);
    mock_http_served += take;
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
    mock_http_cleanup_count++;
    return ESP_OK;
}

/* ---- Compile the REAL module under test ---- */
#include "lamp_fw_manifest.c"

/* =====================================================================
 * Fixtures
 * ===================================================================== */

/* Contract v1 aggregate manifest — all four firmwares. */
static const char *VALID_MANIFEST =
    "{\"generated\":\"2026-08-25T00:00:00Z\",\"firmwares\":["
    "{\"name\":\"custom-wifi\",\"version\":\"1.2.3\",\"slot\":\"ota_0\","
    "\"url\":\"https://ota.alurix.io/custom-wifi/1.2.3/firmware.bin\","
    "\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\","
    "\"size\":998244},"
    "{\"name\":\"esphome\",\"version\":\"2.0.0\",\"slot\":\"ota_0\","
    "\"url\":\"https://ota.alurix.io/esphome/2.0.0/firmware.bin\","
    "\"sha256\":\"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff\","
    "\"size\":1044480},"
    "{\"name\":\"zigbee\",\"version\":\"0.9.1\",\"slot\":\"ota_1\","
    "\"url\":\"https://ota.alurix.io/zigbee/0.9.1/firmware.bin\","
    "\"sha256\":\"ffeeddccbbaa99887766554433221100ffeeddccbbaa99887766554433221100\","
    "\"size\":752488},"
    "{\"name\":\"setup-portal\",\"version\":\"0.4.0\",\"slot\":\"factory\","
    "\"url\":\"https://ota.alurix.io/setup-portal/0.4.0/firmware.bin\","
    "\"sha256\":\"123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef0\","
    "\"size\":969096}"
    "]}";

void setUp(void)
{
    mock_http_reset();
}

void tearDown(void) {}

/* =====================================================================
 * Parse tests (pure — crafted buffers)
 * ===================================================================== */

static void test_parse_valid_four_entry_manifest(void)
{
    /* Contract v1 (§3.1): up to 4 entries of {name, version, slot, url,
     * sha256, size} must all be surfaced. */
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_fw_manifest_parse(VALID_MANIFEST, &m));
    TEST_ASSERT_EQUAL(4, m.count);

    TEST_ASSERT_EQUAL_STRING("custom-wifi", m.entries[0].name);
    TEST_ASSERT_EQUAL_STRING("1.2.3", m.entries[0].version);
    TEST_ASSERT_EQUAL_STRING("ota_0", m.entries[0].slot);
    TEST_ASSERT_EQUAL_STRING(
        "https://ota.alurix.io/custom-wifi/1.2.3/firmware.bin",
        m.entries[0].url);
    TEST_ASSERT_EQUAL_STRING(
        "aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899",
        m.entries[0].sha256);
    TEST_ASSERT_EQUAL(998244, (int)m.entries[0].size);

    TEST_ASSERT_EQUAL_STRING("zigbee", m.entries[2].name);
    TEST_ASSERT_EQUAL_STRING("ota_1", m.entries[2].slot);
    TEST_ASSERT_EQUAL_STRING("setup-portal", m.entries[3].name);
}

/* BUG-273: complete, individually-valid field fragments for composing
 * single-entry manifests. Each test swaps or drops exactly one. */
#define GOOD_SHA \
    "aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899"
#define F_NAME "\"name\":\"custom-wifi\""
#define F_VER  "\"version\":\"1.2.3\""
#define F_SLOT "\"slot\":\"ota_0\""
#define F_URL  "\"url\":\"https://ota.alurix.io/custom-wifi/1.2.3/firmware.bin\""
#define F_SHA  "\"sha256\":\"" GOOD_SHA "\""
#define F_SIZE "\"size\":998244"

/* BUG-273: a manifest whose single entry is built from `fields` must be
 * rejected entry-wise: parse succeeds (per-entry skip semantics) but the
 * entry does not survive. */
static void expect_entry_rejected(const char *fields)
{
    char buf[640];
    snprintf(buf, sizeof(buf), "{\"firmwares\":[{%s}]}", fields);
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL_MESSAGE(ESP_OK, lamp_fw_manifest_parse(buf, &m), fields);
    TEST_ASSERT_EQUAL_MESSAGE(0, m.count, fields);
}

static void test_parse_caps_at_max_entries(void)
{
    /* A fifth (valid) entry must be ignored, not overflow the array. */
    const char *five =
        "{\"firmwares\":["
        "{\"name\":\"a\",\"version\":\"1.0.0\",\"slot\":\"ota_0\","
        "\"url\":\"https://x/a\",\"sha256\":\"" GOOD_SHA "\",\"size\":1},"
        "{\"name\":\"b\",\"version\":\"1.0.0\",\"slot\":\"ota_0\","
        "\"url\":\"https://x/b\",\"sha256\":\"" GOOD_SHA "\",\"size\":2},"
        "{\"name\":\"c\",\"version\":\"1.0.0\",\"slot\":\"ota_1\","
        "\"url\":\"https://x/c\",\"sha256\":\"" GOOD_SHA "\",\"size\":3},"
        "{\"name\":\"d\",\"version\":\"1.0.0\",\"slot\":\"factory\","
        "\"url\":\"https://x/d\",\"sha256\":\"" GOOD_SHA "\",\"size\":4},"
        "{\"name\":\"e\",\"version\":\"1.0.0\",\"slot\":\"ota_0\","
        "\"url\":\"https://x/e\",\"sha256\":\"" GOOD_SHA "\",\"size\":5}"
        "]}";
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_fw_manifest_parse(five, &m));
    TEST_ASSERT_EQUAL(LAMP_FW_MANIFEST_MAX_ENTRIES, m.count);
    TEST_ASSERT_EQUAL_STRING("d", m.entries[3].name);
}

static void test_parse_rejects_entry_missing_name_or_url(void)
{
    /* BUG-273: no string name / no url — rejected as before, but now the
     * other integrity fields are load-bearing too. */
    expect_entry_rejected(F_VER "," F_SLOT "," F_URL "," F_SHA "," F_SIZE);
    expect_entry_rejected("\"name\":\"\"," F_VER "," F_SLOT "," F_URL ","
                          F_SHA "," F_SIZE);
    expect_entry_rejected("\"name\":42," F_VER "," F_SLOT "," F_URL ","
                          F_SHA "," F_SIZE);
    expect_entry_rejected(F_NAME "," F_VER "," F_SLOT "," F_SHA "," F_SIZE);
}

static void test_parse_rejects_entry_missing_version(void)
{
    /* BUG-273: version is required — the portal must never install an
     * image it cannot attribute to a release. */
    expect_entry_rejected(F_NAME "," F_SLOT "," F_URL "," F_SHA "," F_SIZE);
    expect_entry_rejected(F_NAME ",\"version\":\"\"," F_SLOT "," F_URL ","
                          F_SHA "," F_SIZE);
}

static void test_parse_rejects_entry_missing_slot(void)
{
    /* BUG-273: slot is required. */
    expect_entry_rejected(F_NAME "," F_VER "," F_URL "," F_SHA "," F_SIZE);
    expect_entry_rejected(F_NAME "," F_VER ",\"slot\":\"\"," F_URL ","
                          F_SHA "," F_SIZE);
}

static void test_parse_rejects_entry_missing_sha256(void)
{
    /* BUG-273: an entry without a SHA-256 must never be selectable — the
     * download engine would otherwise skip verification entirely. */
    expect_entry_rejected(F_NAME "," F_VER "," F_SLOT "," F_URL "," F_SIZE);
    expect_entry_rejected(F_NAME "," F_VER "," F_SLOT "," F_URL ","
                          "\"sha256\":\"\"," F_SIZE);
}

static void test_parse_rejects_entry_malformed_sha256(void)
{
    /* BUG-273: 63 chars, 65 chars, and 64 non-hex chars all rejected. */
    static const char sha63[] =
        "aabbccddeeff00112233445566778899aabbccddeeff0011223344556677889";
    static const char sha65[] =
        "aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899a";
    static const char sha_nonhex[] =
        "gabbccddeeff00112233445566778899aabbccddeeff00112233445566778899";
    char field[128];

    snprintf(field, sizeof(field), "\"sha256\":\"%s\"", sha63);
    { char f[512]; snprintf(f, sizeof(f), F_NAME "," F_VER "," F_SLOT ","
                            F_URL ",%s," F_SIZE, field);
      expect_entry_rejected(f); }
    snprintf(field, sizeof(field), "\"sha256\":\"%s\"", sha65);
    { char f[512]; snprintf(f, sizeof(f), F_NAME "," F_VER "," F_SLOT ","
                            F_URL ",%s," F_SIZE, field);
      expect_entry_rejected(f); }
    snprintf(field, sizeof(field), "\"sha256\":\"%s\"", sha_nonhex);
    { char f[512]; snprintf(f, sizeof(f), F_NAME "," F_VER "," F_SLOT ","
                            F_URL ",%s," F_SIZE, field);
      expect_entry_rejected(f); }
}

static void test_parse_rejects_entry_non_https_url(void)
{
    /* BUG-273: plain http (or any non-https scheme) is rejected. */
    expect_entry_rejected(F_NAME "," F_VER "," F_SLOT ","
                          "\"url\":\"http://ota.alurix.io/fw.bin\","
                          F_SHA "," F_SIZE);
    expect_entry_rejected(F_NAME "," F_VER "," F_SLOT ","
                          "\"url\":\"ftp://ota.alurix.io/fw.bin\","
                          F_SHA "," F_SIZE);
}

static void test_parse_rejects_entry_bad_size(void)
{
    /* BUG-273: size must be a number strictly greater than zero. */
    expect_entry_rejected(F_NAME "," F_VER "," F_SLOT "," F_URL "," F_SHA);
    expect_entry_rejected(F_NAME "," F_VER "," F_SLOT "," F_URL "," F_SHA ","
                          "\"size\":0");
    expect_entry_rejected(F_NAME "," F_VER "," F_SLOT "," F_URL "," F_SHA ","
                          "\"size\":-1");
    expect_entry_rejected(F_NAME "," F_VER "," F_SLOT "," F_URL "," F_SHA ","
                          "\"size\":\"998244\"");
}

static void test_parse_accepts_fully_valid_entry(void)
{
    /* BUG-273: a complete entry survives with every field populated. */
    char buf[640];
    snprintf(buf, sizeof(buf), "{\"firmwares\":[{%s}]}",
             F_NAME "," F_VER "," F_SLOT "," F_URL "," F_SHA "," F_SIZE);
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_fw_manifest_parse(buf, &m));
    TEST_ASSERT_EQUAL(1, m.count);
    TEST_ASSERT_EQUAL_STRING("custom-wifi", m.entries[0].name);
    TEST_ASSERT_EQUAL_STRING("1.2.3", m.entries[0].version);
    TEST_ASSERT_EQUAL_STRING("ota_0", m.entries[0].slot);
    TEST_ASSERT_EQUAL_STRING(
        "https://ota.alurix.io/custom-wifi/1.2.3/firmware.bin",
        m.entries[0].url);
    TEST_ASSERT_EQUAL_STRING(GOOD_SHA, m.entries[0].sha256);
    TEST_ASSERT_EQUAL(998244, (int)m.entries[0].size);
}

static void test_parse_mixed_valid_and_invalid_entries(void)
{
    /* BUG-273: invalid entries are skipped individually; the valid ones
     * still land, in order, with the count reflecting only survivors. */
    const char *mixed =
        "{\"firmwares\":["
        /* invalid: no sha256 */
        "{\"name\":\"esphome\",\"version\":\"2.0.0\",\"slot\":\"ota_0\","
        "\"url\":\"https://x/e\",\"size\":100},"
        /* valid */
        "{" F_NAME "," F_VER "," F_SLOT "," F_URL "," F_SHA "," F_SIZE "},"
        /* invalid: http url */
        "{\"name\":\"zigbee\",\"version\":\"0.9.1\",\"slot\":\"ota_1\","
        "\"url\":\"http://x/z\",\"sha256\":\"" GOOD_SHA "\",\"size\":100},"
        /* valid */
        "{\"name\":\"zigbee\",\"version\":\"0.9.1\",\"slot\":\"ota_1\","
        "\"url\":\"https://x/z\",\"sha256\":\"" GOOD_SHA "\",\"size\":752488}"
        "]}";
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_fw_manifest_parse(mixed, &m));
    TEST_ASSERT_EQUAL(2, m.count);
    TEST_ASSERT_EQUAL_STRING("custom-wifi", m.entries[0].name);
    TEST_ASSERT_EQUAL_STRING("zigbee", m.entries[1].name);
    TEST_ASSERT_EQUAL(752488, (int)m.entries[1].size);
    /* The rejected esphome/no-sha entry must not be findable */
    TEST_ASSERT_NULL(lamp_fw_manifest_find(&m, "esphome"));
}

static void test_parse_rejects_non_array_firmwares(void)
{
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
                      lamp_fw_manifest_parse("{\"firmwares\":\"nope\"}", &m));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
                      lamp_fw_manifest_parse("{\"other\":[]}", &m));
    TEST_ASSERT_EQUAL(0, m.count);
}

static void test_parse_rejects_invalid_json(void)
{
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
                      lamp_fw_manifest_parse("{not json at all", &m));
}

static void test_parse_null_args(void)
{
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG, lamp_fw_manifest_parse(NULL, &m));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      lamp_fw_manifest_parse("{}", NULL));
}

static void test_find_by_name(void)
{
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_fw_manifest_parse(VALID_MANIFEST, &m));
    const lamp_fw_manifest_entry_t *e = lamp_fw_manifest_find(&m, "zigbee");
    TEST_ASSERT_NOT_NULL(e);
    TEST_ASSERT_EQUAL_STRING("0.9.1", e->version);
    TEST_ASSERT_NULL(lamp_fw_manifest_find(&m, "matter"));
    TEST_ASSERT_NULL(lamp_fw_manifest_find(NULL, "zigbee"));
    TEST_ASSERT_NULL(lamp_fw_manifest_find(&m, NULL));
}

/* =====================================================================
 * Fetch tests (scripted HTTP mock)
 * ===================================================================== */

static void test_fetch_sends_identity_headers(void)
{
    /* D5.4: X-Device-ID / X-Version / X-Firmware on every manifest fetch,
     * with the firmware name and version supplied by the CALLER (the
     * shared component includes no firmware's version.h). */
    mock_http_body = VALID_MANIFEST;
    mock_http_body_len = strlen(VALID_MANIFEST);

    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK,
        lamp_fw_manifest_fetch("https://ota.alurix.io/manifest.json",
                               "setup-portal", "v0.4.0-test", &m));
    TEST_ASSERT_EQUAL(4, m.count);
    TEST_ASSERT_EQUAL_STRING("AA:BB:CC:DD:EE:FF", mock_header_get("X-Device-ID"));
    TEST_ASSERT_EQUAL_STRING("v0.4.0-test", mock_header_get("X-Version"));
    TEST_ASSERT_EQUAL_STRING("setup-portal", mock_header_get("X-Firmware"));
}

static void test_fetch_rejects_null_identity(void)
{
    /* D5.4: identity headers are mandatory — a NULL firmware name or
     * version is an argument error, never a silent header-less fetch. */
    mock_http_body = VALID_MANIFEST;
    mock_http_body_len = strlen(VALID_MANIFEST);

    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
        lamp_fw_manifest_fetch("https://ota.alurix.io/manifest.json",
                               NULL, "v0.4.0", &m));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
        lamp_fw_manifest_fetch("https://ota.alurix.io/manifest.json",
                               "setup-portal", NULL, &m));
    /* Rejected before any HTTP activity */
    TEST_ASSERT_EQUAL(0, mock_header_count);
    TEST_ASSERT_EQUAL(0, (int)mock_http_served);
}

static void test_fetch_truncates_oversized_body_at_4kb(void)
{
    /* Contract v1: the manifest buffer is 4 KB. A larger body is read
     * only up to LAMP_FW_MANIFEST_MAX_SIZE-1 bytes; the resulting
     * truncated JSON must be rejected, not overflow. */
    static char big[6000];
    int off = snprintf(big, sizeof(big), "{\"firmwares\":[");
    while (off < 5500) {
        off += snprintf(big + off, sizeof(big) - off,
                        "{\"name\":\"pad\",\"url\":\"https://x/pad\"},");
    }
    snprintf(big + off, sizeof(big) - off,
             "{\"name\":\"tail\",\"url\":\"https://x/tail\"}]}");

    mock_http_body = big;
    mock_http_body_len = strlen(big);
    TEST_ASSERT_GREATER_THAN(LAMP_FW_MANIFEST_MAX_SIZE, (int)mock_http_body_len);

    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
        lamp_fw_manifest_fetch("https://ota.alurix.io/manifest.json",
                               "setup-portal", "v0", &m));
    /* Read loop must have stopped at the buffer limit */
    TEST_ASSERT_EQUAL((int)(LAMP_FW_MANIFEST_MAX_SIZE - 1), (int)mock_http_served);
    /* Client is cleaned up on the failure path too */
    TEST_ASSERT_EQUAL(1, mock_http_cleanup_count);
}

static void test_fetch_non_200_maps_to_http_error(void)
{
    mock_http_status = 404;
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_ERR_HTTP_BASE + 404,
        lamp_fw_manifest_fetch("https://ota.alurix.io/manifest.json",
                               "setup-portal", "v0", &m));
}

static void test_fetch_connect_failure(void)
{
    mock_http_open_fails = true;
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_FAIL,
        lamp_fw_manifest_fetch("https://ota.alurix.io/manifest.json",
                               "setup-portal", "v0", &m));
    TEST_ASSERT_EQUAL(1, mock_http_cleanup_count);
}

static void test_fetch_null_args(void)
{
    lamp_fw_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
        lamp_fw_manifest_fetch(NULL, "setup-portal", "v0", &m));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
        lamp_fw_manifest_fetch("https://x/m.json", "setup-portal", "v0", NULL));
}

/* =====================================================================
 * Runtime (per-firmware) manifest — schema D2.3 (BUG-11)
 * ===================================================================== */

static const char *VALID_RUNTIME_MANIFEST =
    "{\"name\":\"custom-wifi\",\"version\":\"1.3.0\","
    "\"url\":\"https://ota.alurix.io/custom-wifi/1.3.0/firmware.bin\","
    "\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\","
    "\"size\":998244,"
    "\"summary\":\"Fixed color temperature drift at low brightness\","
    "\"released_at\":\"2026-09-01T17:00:00Z\"}";

static void test_runtime_parse_valid(void)
{
    lamp_fw_runtime_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK,
                      lamp_fw_manifest_parse_runtime(VALID_RUNTIME_MANIFEST, &m));
    TEST_ASSERT_EQUAL_STRING("custom-wifi", m.name);
    TEST_ASSERT_EQUAL_STRING("1.3.0", m.version);
    TEST_ASSERT_EQUAL_STRING(
        "https://ota.alurix.io/custom-wifi/1.3.0/firmware.bin", m.url);
    TEST_ASSERT_EQUAL_STRING(
        "aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899",
        m.sha256);
    TEST_ASSERT_EQUAL(998244, (int)m.size);
    TEST_ASSERT_EQUAL_STRING("Fixed color temperature drift at low brightness",
                             m.summary);
    TEST_ASSERT_EQUAL_STRING("2026-09-01T17:00:00Z", m.released_at);
    TEST_ASSERT_EQUAL(0, (int)m.server_time);  /* fetch-only field */
}

static void test_runtime_parse_ignores_unknown_fields(void)
{
    /* D2.3: clients ignore unknown fields, so additions are non-breaking. */
    const char *extended =
        "{\"name\":\"custom-wifi\",\"version\":\"1.3.0\","
        "\"url\":\"https://x/fw.bin\","
        "\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\","
        "\"size\":100,\"rollout_pct\":25,\"channel\":\"stable\"}";
    lamp_fw_runtime_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_fw_manifest_parse_runtime(extended, &m));
    TEST_ASSERT_EQUAL_STRING("1.3.0", m.version);
    /* Optional summary/released_at default to empty */
    TEST_ASSERT_EQUAL_STRING("", m.summary);
    TEST_ASSERT_EQUAL_STRING("", m.released_at);
}

static void test_runtime_parse_rejects_missing_required_fields(void)
{
    /* Without version/url/sha256(64)/size the entry cannot drive a
     * verified install (§6) — the manifest is rejected whole. */
    static const char *bad[] = {
        /* no name (required: the caller matches it against its own
         * firmware — a verified hash of the wrong image is still the
         * wrong image) */
        "{\"version\":\"1.0.0\",\"url\":\"https://x/f\",\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":1}",
        /* empty name */
        "{\"name\":\"\",\"version\":\"1.0.0\",\"url\":\"https://x/f\",\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":1}",
        /* no version */
        "{\"name\":\"custom-wifi\",\"url\":\"https://x/f\",\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":1}",
        /* no url */
        "{\"name\":\"custom-wifi\",\"version\":\"1.0.0\",\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":1}",
        /* no sha256 */
        "{\"name\":\"custom-wifi\",\"version\":\"1.0.0\",\"url\":\"https://x/f\",\"size\":1}",
        /* short sha256 */
        "{\"name\":\"custom-wifi\",\"version\":\"1.0.0\",\"url\":\"https://x/f\",\"sha256\":\"abc123\",\"size\":1}",
        /* no size */
        "{\"name\":\"custom-wifi\",\"version\":\"1.0.0\",\"url\":\"https://x/f\",\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\"}",
        /* zero size */
        "{\"name\":\"custom-wifi\",\"version\":\"1.0.0\",\"url\":\"https://x/f\",\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":0}",
        /* SH-11: empty version */
        "{\"name\":\"custom-wifi\",\"version\":\"\",\"url\":\"https://x/f\",\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":1}",
        /* SH-11: empty url */
        "{\"name\":\"custom-wifi\",\"version\":\"1.0.0\",\"url\":\"\",\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":1}",
        /* SH-11: 64-char non-hex sha256 */
        "{\"name\":\"custom-wifi\",\"version\":\"1.0.0\",\"url\":\"https://x/f\",\"sha256\":\"gabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":1}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        lamp_fw_runtime_manifest_t m;
        TEST_ASSERT_EQUAL_MESSAGE(ESP_ERR_INVALID_RESPONSE,
                                  lamp_fw_manifest_parse_runtime(bad[i], &m),
                                  bad[i]);
    }
}

static void test_runtime_parse_accepts_the_bench_fixture_http_url(void)
{
    /* The BUG-254 OTA fault fixture (tests/device/helpers/ota_fixture.py)
     * serves http:// firmware URLs; test-API builds accept them at install
     * time (fw_update_install_url_allowed). A scheme rule in the parser
     * would fail every UPD-* HIL case at the update check instead. */
    lamp_fw_runtime_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_fw_manifest_parse_runtime(
        "{\"name\":\"custom-wifi\",\"version\":\"9.9.9\","
        "\"url\":\"http://ota-fixture.local:8765/custom-wifi/firmware.bin\","
        "\"sha256\":\"0abbccddeeff00112233445566778899aabbccddeeff00112233445566778899\","
        "\"size\":1}", &m));
    TEST_ASSERT_EQUAL_STRING("http://ota-fixture.local:8765/custom-wifi/firmware.bin", m.url);
}

static void test_runtime_parse_records_why_it_rejected(void)
{
    /* BUG-343: both parsers return the one code ESP_ERR_INVALID_RESPONSE
     * for every schema problem; the recorded reason is what lets the
     * update client say "manifest missing sha256" instead of "invalid
     * response" on the surfaces a beta tester sends back. */
    lamp_fw_runtime_manifest_t m;

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
                      lamp_fw_manifest_parse_runtime("{broken", &m));
    TEST_ASSERT_EQUAL_STRING("Manifest JSON unparseable.",
                             lamp_fw_manifest_last_error());

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, lamp_fw_manifest_parse_runtime(
        "{\"name\":\"custom-wifi\",\"version\":\"1.0.0\",\"url\":\"https://x/f\",\"size\":1}", &m));
    TEST_ASSERT_EQUAL_STRING("Manifest missing sha256.",
                             lamp_fw_manifest_last_error());

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, lamp_fw_manifest_parse_runtime(
        "{\"name\":\"custom-wifi\",\"version\":\"1.0.0\",\"url\":\"https://x/f\","
        "\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":0}", &m));
    TEST_ASSERT_EQUAL_STRING("Manifest missing size.",
                             lamp_fw_manifest_last_error());

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE, lamp_fw_manifest_parse_runtime(
        "{\"version\":\"1.0.0\",\"url\":\"https://x/f\","
        "\"sha256\":\"aabbccddeeff00112233445566778899aabbccddeeff00112233445566778899\",\"size\":1}", &m));
    TEST_ASSERT_EQUAL_STRING("Manifest missing name.",
                             lamp_fw_manifest_last_error());

    /* A successful parse clears it — a stale reason must never outlive
     * the failure it described. */
    TEST_ASSERT_EQUAL(ESP_OK,
                      lamp_fw_manifest_parse_runtime(VALID_RUNTIME_MANIFEST, &m));
    TEST_ASSERT_NULL(lamp_fw_manifest_last_error());

    /* The aggregate (portal contract v1) parser records the same way. */
    lamp_fw_manifest_t agg;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
                      lamp_fw_manifest_parse("{\"firmwares\": 3}", &agg));
    TEST_ASSERT_EQUAL_STRING("Manifest missing firmwares list.",
                             lamp_fw_manifest_last_error());
}

static void test_runtime_fetch_failure_does_not_leave_a_stale_parse_reason(void)
{
    /* A 404 on the fetch is an HTTP error, not a schema error: the caller
     * must see "HTTP 404" via lamp_err_str, not last week's parse reason. */
    lamp_fw_runtime_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
                      lamp_fw_manifest_parse_runtime("{broken", &m));
    TEST_ASSERT_NOT_NULL(lamp_fw_manifest_last_error());

    mock_http_reset();
    mock_http_status = 404;
    TEST_ASSERT_EQUAL(ESP_ERR_HTTP_BASE + 404,
                      lamp_fw_manifest_fetch_runtime("https://ota/x.json",
                                                     "custom-wifi", "1.0.0", &m));
    TEST_ASSERT_NULL(lamp_fw_manifest_last_error());
}

static void test_runtime_parse_rejects_invalid_json_and_nulls(void)
{
    lamp_fw_runtime_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
                      lamp_fw_manifest_parse_runtime("{broken", &m));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      lamp_fw_manifest_parse_runtime(NULL, &m));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
                      lamp_fw_manifest_parse_runtime("{}", NULL));
}

static void test_runtime_fetch_sends_identity_headers_and_captures_date(void)
{
    /* D5.4 identity headers apply to the runtime channel too (§3.2), and
     * the response Date header becomes server_time — the clock anchor for
     * the once-per-day cap (no NTP on this firmware). */
    mock_http_body = VALID_RUNTIME_MANIFEST;
    mock_http_body_len = strlen(VALID_RUNTIME_MANIFEST);
    mock_http_date = "Tue, 25 Aug 2026 17:00:00 GMT";

    lamp_fw_runtime_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_fw_manifest_fetch_runtime(
        "https://ota.alurix.io/custom-wifi/manifest.json",
        "custom-wifi", "v0.4.0-5-gabc123", &m));

    TEST_ASSERT_EQUAL_STRING("AA:BB:CC:DD:EE:FF", mock_header_get("X-Device-ID"));
    TEST_ASSERT_EQUAL_STRING("v0.4.0-5-gabc123", mock_header_get("X-Version"));
    TEST_ASSERT_EQUAL_STRING("custom-wifi", mock_header_get("X-Firmware"));
    TEST_ASSERT_EQUAL_STRING("1.3.0", m.version);
    TEST_ASSERT_EQUAL(1787677200LL, (long long)m.server_time);
}

static void test_runtime_fetch_without_date_header(void)
{
    mock_http_body = VALID_RUNTIME_MANIFEST;
    mock_http_body_len = strlen(VALID_RUNTIME_MANIFEST);
    mock_http_date = NULL;

    lamp_fw_runtime_manifest_t m;
    TEST_ASSERT_EQUAL(ESP_OK, lamp_fw_manifest_fetch_runtime(
        "https://x/manifest.json", "custom-wifi", "v0", &m));
    TEST_ASSERT_EQUAL(0, (int)m.server_time);
}

static void test_runtime_fetch_error_paths(void)
{
    lamp_fw_runtime_manifest_t m;

    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
        lamp_fw_manifest_fetch_runtime(NULL, "custom-wifi", "v0", &m));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
        lamp_fw_manifest_fetch_runtime("https://x/m.json", NULL, "v0", &m));
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_ARG,
        lamp_fw_manifest_fetch_runtime("https://x/m.json", "custom-wifi", NULL, &m));

    mock_http_status = 404;
    TEST_ASSERT_EQUAL(ESP_ERR_HTTP_BASE + 404,
        lamp_fw_manifest_fetch_runtime("https://x/m.json", "custom-wifi", "v0", &m));
    TEST_ASSERT_EQUAL(1, mock_http_cleanup_count);

    /* SH-11: socket read error (< 0) or incomplete transfer returns ESP_FAIL,
     * not ESP_ERR_INVALID_RESPONSE ("manifest JSON unparseable"). */
    mock_http_reset();
    mock_http_body = VALID_RUNTIME_MANIFEST;
    mock_http_body_len = strlen(VALID_RUNTIME_MANIFEST);
    mock_http_read_fails = true;
    TEST_ASSERT_EQUAL(ESP_FAIL,
        lamp_fw_manifest_fetch_runtime("https://x/m.json", "custom-wifi", "v0", &m));
    TEST_ASSERT_NULL(lamp_fw_manifest_last_error());

    /* The connection drops 32 bytes into a body declared longer. */
    mock_http_reset();
    mock_http_body = VALID_RUNTIME_MANIFEST;
    mock_http_body_len = 32;
    mock_http_content_length = (int)strlen(VALID_RUNTIME_MANIFEST);
    TEST_ASSERT_EQUAL(ESP_FAIL,
        lamp_fw_manifest_fetch_runtime("https://x/m.json", "custom-wifi", "v0", &m));
    TEST_ASSERT_NULL(lamp_fw_manifest_last_error());

    /* A body larger than the buffer is a bad manifest, said so. */
    mock_http_reset();
    mock_http_body = VALID_RUNTIME_MANIFEST;
    mock_http_body_len = strlen(VALID_RUNTIME_MANIFEST);
    mock_http_content_length = LAMP_FW_MANIFEST_MAX_SIZE + 10;
    TEST_ASSERT_EQUAL(ESP_ERR_INVALID_RESPONSE,
        lamp_fw_manifest_fetch_runtime("https://x/m.json", "custom-wifi", "v0", &m));
    TEST_ASSERT_EQUAL_STRING("Manifest too large.", lamp_fw_manifest_last_error());

    /* No Content-Length (chunked / close-delimited): the whole body is read
     * and parsed — there is nothing to compare it against. */
    mock_http_reset();
    mock_http_body = VALID_RUNTIME_MANIFEST;
    mock_http_body_len = strlen(VALID_RUNTIME_MANIFEST);
    mock_http_content_length = 0;
    TEST_ASSERT_EQUAL(ESP_OK,
        lamp_fw_manifest_fetch_runtime("https://x/m.json", "custom-wifi", "v0", &m));
}

/* =====================================================================
 * HTTP Date parsing (pure)
 * ===================================================================== */

static void test_http_date_parses_valid_dates(void)
{
    TEST_ASSERT_EQUAL(1787677200LL,
        (long long)lamp_http_date_to_epoch("Tue, 25 Aug 2026 17:00:00 GMT"));
    TEST_ASSERT_EQUAL(951827445LL,
        (long long)lamp_http_date_to_epoch("Tue, 29 Feb 2000 12:30:45 GMT"));
    TEST_ASSERT_EQUAL(0LL,
        (long long)lamp_http_date_to_epoch("Thu, 01 Jan 1970 00:00:00 GMT"));
}

static void test_http_date_rejects_garbage(void)
{
    TEST_ASSERT_EQUAL(-1, (int)lamp_http_date_to_epoch(NULL));
    TEST_ASSERT_EQUAL(-1, (int)lamp_http_date_to_epoch(""));
    TEST_ASSERT_EQUAL(-1, (int)lamp_http_date_to_epoch("not a date"));
    TEST_ASSERT_EQUAL(-1, (int)lamp_http_date_to_epoch("Tue, 25 Foo 2026 17:00:00 GMT"));
    TEST_ASSERT_EQUAL(-1, (int)lamp_http_date_to_epoch("Tue, 25 Aug 2026 25:00:00 GMT"));
    TEST_ASSERT_EQUAL(-1, (int)lamp_http_date_to_epoch("Tue, 25 Aug 2026 17:00:00 PST"));
    TEST_ASSERT_EQUAL(-1, (int)lamp_http_date_to_epoch("Tue, 25 Aug 1969 17:00:00 GMT"));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_parse_valid_four_entry_manifest);
    RUN_TEST(test_parse_caps_at_max_entries);
    RUN_TEST(test_parse_rejects_entry_missing_name_or_url);
    RUN_TEST(test_parse_rejects_entry_missing_version);
    RUN_TEST(test_parse_rejects_entry_missing_slot);
    RUN_TEST(test_parse_rejects_entry_missing_sha256);
    RUN_TEST(test_parse_rejects_entry_malformed_sha256);
    RUN_TEST(test_parse_rejects_entry_non_https_url);
    RUN_TEST(test_parse_rejects_entry_bad_size);
    RUN_TEST(test_parse_accepts_fully_valid_entry);
    RUN_TEST(test_parse_mixed_valid_and_invalid_entries);
    RUN_TEST(test_parse_rejects_non_array_firmwares);
    RUN_TEST(test_parse_rejects_invalid_json);
    RUN_TEST(test_parse_null_args);
    RUN_TEST(test_find_by_name);
    RUN_TEST(test_fetch_sends_identity_headers);
    RUN_TEST(test_fetch_rejects_null_identity);
    RUN_TEST(test_fetch_truncates_oversized_body_at_4kb);
    RUN_TEST(test_fetch_non_200_maps_to_http_error);
    RUN_TEST(test_fetch_connect_failure);
    RUN_TEST(test_fetch_null_args);
    RUN_TEST(test_runtime_parse_valid);
    RUN_TEST(test_runtime_parse_ignores_unknown_fields);
    RUN_TEST(test_runtime_parse_rejects_missing_required_fields);
    RUN_TEST(test_runtime_parse_accepts_the_bench_fixture_http_url);
    RUN_TEST(test_runtime_parse_records_why_it_rejected);
    RUN_TEST(test_runtime_fetch_failure_does_not_leave_a_stale_parse_reason);
    RUN_TEST(test_runtime_parse_rejects_invalid_json_and_nulls);
    RUN_TEST(test_runtime_fetch_sends_identity_headers_and_captures_date);
    RUN_TEST(test_runtime_fetch_without_date_header);
    RUN_TEST(test_runtime_fetch_error_paths);
    RUN_TEST(test_http_date_parses_valid_dates);
    RUN_TEST(test_http_date_rejects_garbage);
    return UNITY_END();
}
