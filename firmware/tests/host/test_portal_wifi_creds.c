// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal: a Zigbee lamp keeps no Wi-Fi
 * credentials (BUG-454, BUG-458)
 *
 * REQ §6 (Setup Portal) / audit ZB-17: Zigbee never uses Wi-Fi after setup,
 * yet two copies could remain in NVS:
 *   - NVS_NS_WIFI_CREDS ("wifi_creds"): credentials typed in the portal.
 *   - "nvs.net80211": ESP-IDF's Wi-Fi driver copy written when custom-wifi or
 *     esphome ran earlier and fell back to the portal without a factory reset.
 *
 * Choosing Zigbee erases both namespaces (probing nvs.net80211 read-only first
 * so a factory-fresh board does not materialize an empty namespace). Choosing
 * a Wi-Fi protocol leaves both alone.
 *
 * Compiles the REAL firmware/setup-portal/src/portal_wifi_creds.c by
 * #include over an in-memory NVS that records every call per namespace. Both
 * callers in main.c (provision_post_handler, portal_download_verified_cb) go
 * through it; test_credential_handling_wiring.py pins that wiring.
 */

#include "unity.h"

#include <stdbool.h>
#include <string.h>

#include "esp_err.h"
#include "nvs.h"

/* ---- Recording per-namespace NVS -------------------------------------- */

#define HANDLE_WIFI_CREDS   7u
#define HANDLE_NET80211     8u
#define HANDLE_OTHER        9u

typedef struct {
    int  ro_opens;
    int  rw_opens;
    int  erase_alls;
    int  commits;
    int  closes;
    bool erased_before_commit;
    esp_err_t ro_result;
    esp_err_t rw_result;
} ns_rec_t;

static ns_rec_t s_wifi_creds;
static ns_rec_t s_net80211;
static int      s_unexpected_opens;

static ns_rec_t *rec_for_name(const char *ns, nvs_handle_t *out_handle)
{
    if (strcmp(ns, "wifi_creds") == 0) {
        *out_handle = HANDLE_WIFI_CREDS;
        return &s_wifi_creds;
    }
    if (strcmp(ns, "nvs.net80211") == 0) {
        *out_handle = HANDLE_NET80211;
        return &s_net80211;
    }
    *out_handle = HANDLE_OTHER;
    return NULL;
}

static ns_rec_t *rec_for_handle(nvs_handle_t h)
{
    if (h == HANDLE_WIFI_CREDS) return &s_wifi_creds;
    if (h == HANDLE_NET80211)   return &s_net80211;
    return NULL;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h)
{
    nvs_handle_t handle = 0;
    ns_rec_t *rec = rec_for_name(ns, &handle);
    if (rec == NULL) {
        s_unexpected_opens++;
        return ESP_FAIL;
    }
    *h = handle;
    if (mode == NVS_READONLY) {
        rec->ro_opens++;
        return rec->ro_result;
    }
    rec->rw_opens++;
    return rec->rw_result;
}

esp_err_t nvs_erase_all(nvs_handle_t h)
{
    ns_rec_t *rec = rec_for_handle(h);
    TEST_ASSERT_NOT_NULL(rec);
    rec->erase_alls++;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    ns_rec_t *rec = rec_for_handle(h);
    TEST_ASSERT_NOT_NULL(rec);
    rec->erased_before_commit = (rec->erase_alls > 0);
    rec->commits++;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    ns_rec_t *rec = rec_for_handle(h);
    TEST_ASSERT_NOT_NULL(rec);
    rec->closes++;
}

#include "../../setup-portal/src/portal_wifi_creds.c"

void setUp(void)
{
    memset(&s_wifi_creds, 0, sizeof(s_wifi_creds));
    memset(&s_net80211, 0, sizeof(s_net80211));
    s_wifi_creds.ro_result = ESP_OK;
    s_wifi_creds.rw_result = ESP_OK;
    s_net80211.ro_result = ESP_OK;
    s_net80211.rw_result = ESP_OK;
    s_unexpected_opens = 0;
}
void tearDown(void) {}

static void test_zigbee_erases_wifi_creds_and_driver_nvs_when_present(void)
{
    /* BUG-454 + BUG-458: both wifi_creds and nvs.net80211 exist on flash
     * (lamp ran custom-wifi, fell back to portal, then chose Zigbee). */
    TEST_ASSERT_TRUE(portal_wifi_creds_forget("zigbee"));
    TEST_ASSERT_EQUAL_INT(0, s_unexpected_opens);

    TEST_ASSERT_EQUAL_INT(1, s_wifi_creds.rw_opens);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, s_wifi_creds.erase_alls,
        "choosing Zigbee left the Wi-Fi password in wifi_creds");
    TEST_ASSERT_EQUAL_INT(1, s_wifi_creds.commits);
    TEST_ASSERT_TRUE(s_wifi_creds.erased_before_commit);
    TEST_ASSERT_EQUAL_INT(1, s_wifi_creds.closes);

    TEST_ASSERT_EQUAL_INT(1, s_net80211.ro_opens);
    TEST_ASSERT_EQUAL_INT(1, s_net80211.rw_opens);
    TEST_ASSERT_EQUAL_INT_MESSAGE(1, s_net80211.erase_alls,
        "choosing Zigbee left the Wi-Fi driver credentials in nvs.net80211 (BUG-458)");
    TEST_ASSERT_EQUAL_INT(1, s_net80211.commits);
    TEST_ASSERT_TRUE(s_net80211.erased_before_commit);
    TEST_ASSERT_EQUAL_INT(2, s_net80211.closes);
}

static void test_zigbee_skips_driver_nvs_write_when_absent(void)
{
    /* Factory-fresh board: nvs.net80211 does not exist yet. Read-only probe
     * returns NOT_FOUND so we never materialize an empty driver namespace. */
    s_net80211.ro_result = ESP_ERR_NVS_NOT_FOUND;

    TEST_ASSERT_TRUE(portal_wifi_creds_forget("zigbee"));
    TEST_ASSERT_EQUAL_INT(1, s_wifi_creds.erase_alls);
    TEST_ASSERT_EQUAL_INT(1, s_net80211.ro_opens);
    TEST_ASSERT_EQUAL_INT(0, s_net80211.rw_opens);
    TEST_ASSERT_EQUAL_INT(0, s_net80211.erase_alls);
    TEST_ASSERT_EQUAL_INT(0, s_net80211.closes);
}

static void test_zigbee_still_erases_driver_nvs_when_wifi_creds_open_fails(void)
{
    /* Even if wifi_creds fails to open, nvs.net80211 must still be erased. */
    s_wifi_creds.rw_result = ESP_FAIL;

    TEST_ASSERT_TRUE(portal_wifi_creds_forget("zigbee"));
    TEST_ASSERT_EQUAL_INT(0, s_wifi_creds.erase_alls);
    TEST_ASSERT_EQUAL_INT(1, s_net80211.erase_alls);
    TEST_ASSERT_EQUAL_INT(1, s_net80211.commits);
}

static void test_wifi_protocols_leave_both_namespaces_alone(void)
{
    static const char *const protocols[] = { "custom-wifi", "esphome", "", NULL };
    for (size_t i = 0; i < sizeof(protocols) / sizeof(protocols[0]); i++) {
        setUp();
        TEST_ASSERT_FALSE(portal_wifi_creds_forget(protocols[i]));
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, s_wifi_creds.rw_opens + s_wifi_creds.ro_opens,
            "a Wi-Fi protocol touched wifi_creds");
        TEST_ASSERT_EQUAL_INT_MESSAGE(0, s_net80211.rw_opens + s_net80211.ro_opens,
            "a Wi-Fi protocol touched nvs.net80211");
    }
}

static void test_only_the_exact_protocol_name_counts(void)
{
    TEST_ASSERT_FALSE(portal_wifi_creds_forget("zigbee2"));
    TEST_ASSERT_FALSE(portal_wifi_creds_forget("Zigbee"));
    TEST_ASSERT_EQUAL_INT(0, s_wifi_creds.rw_opens + s_net80211.ro_opens);
}

static void test_zigbee_still_reports_true_when_nvs_will_not_open(void)
{
    /* The caller stores credentials only on false, so a failed open must
     * not turn a Zigbee provision into one that writes the password. */
    s_wifi_creds.rw_result = ESP_FAIL;
    s_net80211.ro_result = ESP_FAIL;
    TEST_ASSERT_TRUE(portal_wifi_creds_forget("zigbee"));
    TEST_ASSERT_EQUAL_INT(0, s_wifi_creds.erase_alls);
    TEST_ASSERT_EQUAL_INT(0, s_wifi_creds.closes);
    TEST_ASSERT_EQUAL_INT(0, s_net80211.erase_alls);
    TEST_ASSERT_EQUAL_INT(0, s_net80211.closes);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_zigbee_erases_wifi_creds_and_driver_nvs_when_present);
    RUN_TEST(test_zigbee_skips_driver_nvs_write_when_absent);
    RUN_TEST(test_zigbee_still_erases_driver_nvs_when_wifi_creds_open_fails);
    RUN_TEST(test_wifi_protocols_leave_both_namespaces_alone);
    RUN_TEST(test_only_the_exact_protocol_name_counts);
    RUN_TEST(test_zigbee_still_reports_true_when_nvs_will_not_open);
    return UNITY_END();
}
