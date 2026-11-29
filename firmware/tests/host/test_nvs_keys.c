// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — NVS Key Length Validation Tests
 *
 * ESP-IDF has a hard limit of 15 characters for NVS key strings.
 * This test ensures all NVS_KEY_* and NVS_NS_* constants in lamp_nvs.h comply,
 * and parses lamp_nvs.h directly so no newly added macro can be omitted.
 *
 * If this test fails, a key was added that's too long or missing from the
 * explicit test table. Shorten it and update all usages. See AGENTS.md §6.
 */

#include "unity.h"
#include "lamp_nvs.h"
#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

/* ESP-IDF NVS key length limit (not including null terminator) */
#define NVS_KEY_MAX_LEN 15

/* ESP-IDF NVS namespace length limit (not including null terminator) */
#define NVS_NS_MAX_LEN 15

void setUp(void) {}
void tearDown(void) {}

/* =========================================================================
 * Namespace length tests
 * ========================================================================= */

void test_ns_wifi_creds_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_NS_MAX_LEN, strlen(NVS_NS_WIFI_CREDS),
        "NVS_NS_WIFI_CREDS exceeds 15-char limit"
    );
}

void test_ns_device_config_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_NS_MAX_LEN, strlen(NVS_NS_DEVICE_CONFIG),
        "NVS_NS_DEVICE_CONFIG exceeds 15-char limit"
    );
}

void test_ns_fx_engine_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_NS_MAX_LEN, strlen(NVS_NS_FX_ENGINE),
        "NVS_NS_FX_ENGINE exceeds 15-char limit"
    );
}

void test_ns_thermal_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_NS_MAX_LEN, strlen(NVS_NS_THERMAL),
        "NVS_NS_THERMAL exceeds 15-char limit"
    );
}

/* =========================================================================
 * Key length tests
 * ========================================================================= */

void test_key_wifi_ssid_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_WIFI_SSID),
        "NVS_KEY_WIFI_SSID exceeds 15-char limit"
    );
}

void test_key_wifi_pass_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_WIFI_PASS),
        "NVS_KEY_WIFI_PASS exceeds 15-char limit"
    );
}

void test_key_wifi_rssi_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_WIFI_RSSI),
        "NVS_KEY_WIFI_RSSI exceeds 15-char limit"
    );
}

void test_key_protocol_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_PROTOCOL),
        "NVS_KEY_PROTOCOL exceeds 15-char limit"
    );
}

void test_key_device_name_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_DEVICE_NAME),
        "NVS_KEY_DEVICE_NAME exceeds 15-char limit"
    );
}

void test_key_enclosure_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_ENCLOSURE),
        "NVS_KEY_ENCLOSURE exceeds 15-char limit"
    );
}

void test_key_ww_boost_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_WW_BOOST),
        "NVS_KEY_WW_BOOST exceeds 15-char limit"
    );
}

void test_key_power_on_mode_length(void)
{
    /* Deprecated since schema v3 (BUG-246) but still read by the migration. */
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_POWER_ON_MODE),
        "NVS_KEY_POWER_ON_MODE exceeds 15-char limit"
    );
}

/* Schema v3 (BUG-246): the canonical power-on key */
void test_key_boot_power_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_BOOT_POWER),
        "NVS_KEY_BOOT_POWER exceeds 15-char limit"
    );
}

void test_key_boot_power_is_not_the_deprecated_key(void)
{
    /* The whole point of v3 is that the two firmwares stop sharing one
     * key with two meanings — the new key must be a different string. */
    TEST_ASSERT_NOT_EQUAL(0, strcmp(NVS_KEY_BOOT_POWER, NVS_KEY_POWER_ON_MODE));
}

void test_key_provisioned_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_PROVISIONED),
        "NVS_KEY_PROVISIONED exceeds 15-char limit"
    );
}

// BUG-4: Verify NVS_KEY_BOOT_COUNT length is within 15-character ESP-IDF NVS key limit
void test_key_boot_count_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_BOOT_COUNT),
        "NVS_KEY_BOOT_COUNT exceeds 15-char limit"
    );
}

void test_key_fx_state_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_FX_STATE),
        "NVS_KEY_FX_STATE exceeds 15-char limit"
    );
}

void test_key_temp_offset_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_TEMP_OFFSET),
        "NVS_KEY_TEMP_OFFSET exceeds 15-char limit"
    );
}

void test_key_thermal_logs_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_THERMAL_LOGS),
        "NVS_KEY_THERMAL_LOGS exceeds 15-char limit"
    );
}

void test_key_first_connect_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_FIRST_CONNECT),
        "NVS_KEY_FIRST_CONNECT exceeds 15-char limit"
    );
}

void test_key_conn_error_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_CONN_ERROR),
        "NVS_KEY_CONN_ERROR exceeds 15-char limit"
    );
}

void test_key_dl_pending_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_DL_PENDING),
        "NVS_KEY_DL_PENDING exceeds 15-char limit"
    );
}

void test_key_dl_fw_key_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_DL_FW_KEY),
        "NVS_KEY_DL_FW_KEY exceeds 15-char limit"
    );
}

void test_key_static_ip_en_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_STATIC_IP_EN),
        "NVS_KEY_STATIC_IP_EN exceeds 15-char limit"
    );
}

void test_key_static_ip_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_STATIC_IP),
        "NVS_KEY_STATIC_IP exceeds 15-char limit"
    );
}

void test_key_netmask_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_NETMASK),
        "NVS_KEY_NETMASK exceeds 15-char limit"
    );
}

void test_key_gateway_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_GATEWAY),
        "NVS_KEY_GATEWAY exceeds 15-char limit"
    );
}

void test_key_dns_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_DNS),
        "NVS_KEY_DNS exceeds 15-char limit"
    );
}

void test_key_cust_thresh_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_CUSTOM_THRESH),
        "NVS_KEY_CUSTOM_THRESH exceeds 15-char limit"
    );
}

void test_key_therm_mode_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_THERM_MODE),
        "NVS_KEY_THERM_MODE exceeds 15-char limit"
    );
}

void test_key_schema_ver_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_SCHEMA_VER),
        "NVS_KEY_SCHEMA_VER exceeds 15-char limit"
    );
}

void test_key_boot_fails_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_BOOT_FAILS),
        "NVS_KEY_BOOT_FAILS exceeds 15-char limit"
    );
}

/* Schema v2 (BUG-11): update client keys */

void test_key_upd_last_check_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_UPD_LAST_CHECK),
        "NVS_KEY_UPD_LAST_CHECK exceeds 15-char limit"
    );
}

void test_key_upd_dismissed_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_UPD_DISMISSED),
        "NVS_KEY_UPD_DISMISSED exceeds 15-char limit"
    );
}

void test_key_upd_seen_ver_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_UPD_SEEN_VER),
        "NVS_KEY_UPD_SEEN_VER exceeds 15-char limit"
    );
}

void test_key_upd_seen_sum_length(void)
{
    TEST_ASSERT_LESS_OR_EQUAL_MESSAGE(
        NVS_KEY_MAX_LEN, strlen(NVS_KEY_UPD_SEEN_SUM),
        "NVS_KEY_UPD_SEEN_SUM exceeds 15-char limit"
    );
}

/* =========================================================================
 * Exhaustive header scan (SH-22): ensure every NVS_NS_* and NVS_KEY_* macro
 * in lamp_nvs.h is <= 15 chars AND listed in our known macro table.
 * ========================================================================= */

static const char *const s_known_nvs_macros[] = {
    "NVS_NS_WIFI_CREDS",
    "NVS_NS_DEVICE_CONFIG",
    "NVS_NS_FX_ENGINE",
    "NVS_NS_THERMAL",
    "NVS_KEY_WIFI_SSID",
    "NVS_KEY_WIFI_PASS",
    "NVS_KEY_WIFI_RSSI",
    "NVS_KEY_STATIC_IP_EN",
    "NVS_KEY_STATIC_IP",
    "NVS_KEY_NETMASK",
    "NVS_KEY_GATEWAY",
    "NVS_KEY_DNS",
    "NVS_KEY_PROTOCOL",
    "NVS_KEY_DEVICE_NAME",
    "NVS_KEY_ENCLOSURE",
    "NVS_KEY_WW_BOOST",
    "NVS_KEY_BOOT_POWER",
    "NVS_KEY_POWER_ON_MODE",
    "NVS_KEY_PROVISIONED",
    "NVS_KEY_BOOT_COUNT",
    "NVS_KEY_SCHEMA_VER",
    "NVS_KEY_BOOT_FAILS",
    "NVS_KEY_UPD_LAST_CHECK",
    "NVS_KEY_UPD_DISMISSED",
    "NVS_KEY_UPD_SEEN_VER",
    "NVS_KEY_UPD_SEEN_SUM",
    "NVS_KEY_FX_STATE",
    "NVS_KEY_TEMP_OFFSET",
    "NVS_KEY_THERMAL_LOGS",
    "NVS_KEY_CUSTOM_THRESH",
    "NVS_KEY_THERM_MODE",
    "NVS_KEY_FIRST_CONNECT",
    "NVS_KEY_CONN_ERROR",
    "NVS_KEY_DL_PENDING",
    "NVS_KEY_DL_FW_KEY",
};

static FILE *open_lamp_nvs_header(void)
{
#ifdef LAMP_NVS_HEADER_PATH
    FILE *f = fopen(LAMP_NVS_HEADER_PATH, "r");
    if (f) return f;
#endif
    const char *candidates[] = {
        "../../shared/include/lamp_nvs.h",
        "../../../firmware/shared/include/lamp_nvs.h",
        "../firmware/shared/include/lamp_nvs.h",
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        FILE *fp = fopen(candidates[i], "r");
        if (fp) return fp;
    }
    return NULL;
}

void test_all_lamp_nvs_h_macros_within_limit_and_covered(void)
{
    FILE *f = open_lamp_nvs_header();
    TEST_ASSERT_NOT_NULL_MESSAGE(f, "Could not open firmware/shared/include/lamp_nvs.h");

    char line[512];
    size_t macros_found = 0;

    while (fgets(line, sizeof(line), f)) {
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "#define", 7) != 0) continue;
        p += 7;
        while (*p == ' ' || *p == '\t') p++;

        if (strncmp(p, "NVS_NS_", 7) != 0 && strncmp(p, "NVS_KEY_", 8) != 0) {
            continue;
        }

        char macro_name[64];
        size_t name_len = 0;
        while (p[name_len] && !isspace((unsigned char)p[name_len]) &&
               name_len < sizeof(macro_name) - 1) {
            macro_name[name_len] = p[name_len];
            name_len++;
        }
        macro_name[name_len] = '\0';

        const char *q1 = strchr(p + name_len, '"');
        TEST_ASSERT_NOT_NULL_MESSAGE(q1, macro_name);
        const char *q2 = strchr(q1 + 1, '"');
        TEST_ASSERT_NOT_NULL_MESSAGE(q2, macro_name);

        size_t val_len = (size_t)(q2 - (q1 + 1));
        char msg[160];
        snprintf(msg, sizeof(msg), "%s in lamp_nvs.h has length %zu (> 15)",
                 macro_name, val_len);
        TEST_ASSERT_LESS_OR_EQUAL_size_t_MESSAGE(NVS_KEY_MAX_LEN, val_len, msg);

        bool known = false;
        size_t known_count = sizeof(s_known_nvs_macros) / sizeof(s_known_nvs_macros[0]);
        for (size_t i = 0; i < known_count; i++) {
            if (strcmp(macro_name, s_known_nvs_macros[i]) == 0) {
                known = true;
                break;
            }
        }
        snprintf(msg, sizeof(msg),
                 "%s in lamp_nvs.h is missing from test_nvs_keys.c", macro_name);
        TEST_ASSERT_TRUE_MESSAGE(known, msg);
        macros_found++;
    }

    fclose(f);
    TEST_ASSERT_EQUAL_size_t_MESSAGE(
        sizeof(s_known_nvs_macros) / sizeof(s_known_nvs_macros[0]),
        macros_found,
        "Mismatch between lamp_nvs.h macro count and s_known_nvs_macros in test_nvs_keys.c"
    );
}

/* =========================================================================
 * Main — Unity test runner
 * ========================================================================= */

int main(void)
{
    UNITY_BEGIN();

    /* Namespaces */
    RUN_TEST(test_ns_wifi_creds_length);
    RUN_TEST(test_ns_device_config_length);
    RUN_TEST(test_ns_fx_engine_length);
    RUN_TEST(test_ns_thermal_length);

    /* Keys */
    RUN_TEST(test_key_wifi_ssid_length);
    RUN_TEST(test_key_wifi_pass_length);
    RUN_TEST(test_key_wifi_rssi_length);
    RUN_TEST(test_key_protocol_length);
    RUN_TEST(test_key_device_name_length);
    RUN_TEST(test_key_enclosure_length);
    RUN_TEST(test_key_ww_boost_length);
    RUN_TEST(test_key_power_on_mode_length);
    RUN_TEST(test_key_boot_power_length);
    RUN_TEST(test_key_boot_power_is_not_the_deprecated_key);
    RUN_TEST(test_key_provisioned_length);
    RUN_TEST(test_key_boot_count_length);
    RUN_TEST(test_key_fx_state_length);
    RUN_TEST(test_key_temp_offset_length);
    RUN_TEST(test_key_thermal_logs_length);
    RUN_TEST(test_key_first_connect_length);
    RUN_TEST(test_key_conn_error_length);
    RUN_TEST(test_key_dl_pending_length);
    RUN_TEST(test_key_dl_fw_key_length);
    RUN_TEST(test_key_static_ip_en_length);
    RUN_TEST(test_key_static_ip_length);
    RUN_TEST(test_key_netmask_length);
    RUN_TEST(test_key_gateway_length);
    RUN_TEST(test_key_dns_length);
    RUN_TEST(test_key_cust_thresh_length);
    RUN_TEST(test_key_therm_mode_length);
    RUN_TEST(test_key_schema_ver_length);
    RUN_TEST(test_key_boot_fails_length);
    RUN_TEST(test_key_upd_last_check_length);
    RUN_TEST(test_key_upd_dismissed_length);
    RUN_TEST(test_key_upd_seen_ver_length);
    RUN_TEST(test_key_upd_seen_sum_length);
    RUN_TEST(test_all_lamp_nvs_h_macros_within_limit_and_covered);

    return UNITY_END();
}
