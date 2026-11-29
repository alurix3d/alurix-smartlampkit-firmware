// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal stored device name (SP-05)
 *
 * REQ §6 (Setup Portal): setting a lamp up again — a new router, say — must
 * not rename it. The page never sends dev_name, and the portal used to write
 * the MAC default on every /api/provision without one, and "Smart Lamp" from
 * the download-verified callback, over whatever name the lamp had.
 *
 * Compiles the REAL firmware/setup-portal/src/portal_device_name.c by
 * #include over an in-memory NVS string and an esp_read_mac shim, with the
 * real lamp_device_name.c behind it. Both callers in main.c
 * (provision_post_handler, portal_download_verified_cb) go through it.
 */

#include "unity.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_err.h"
#include "nvs.h"

/* ---- esp_mac shim ---------------------------------------------------- */

typedef int esp_mac_type_t;
#define ESP_MAC_WIFI_STA 0
static const uint8_t TEST_MAC[6] = {0x58, 0x8C, 0x81, 0x12, 0xAB, 0xCD};
static esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    (void)type;
    memcpy(mac, TEST_MAC, 6);
    return ESP_OK;
}

/* ---- One NVS string: dev_name ---------------------------------------- */

static char s_name[64];
static bool s_has_name;
static int s_writes;

esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *l)
{
    (void)h;
    if (strcmp(k, "dev_name") != 0 || !s_has_name) return ESP_ERR_NVS_NOT_FOUND;
    size_t need = strlen(s_name) + 1;
    if (v == NULL) { *l = need; return ESP_OK; }
    if (*l < need) return ESP_FAIL;
    memcpy(v, s_name, need);
    *l = need;
    return ESP_OK;
}

esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v)
{
    (void)h;
    TEST_ASSERT_EQUAL_STRING("dev_name", k);
    strncpy(s_name, v, sizeof(s_name) - 1);
    s_has_name = true;
    s_writes++;
    return ESP_OK;
}

#include "../../setup-portal/src/portal_device_name.c"

void setUp(void)
{
    memset(s_name, 0, sizeof(s_name));
    s_has_name = false;
    s_writes = 0;
}
void tearDown(void) {}

static void store(const char *name)
{
    strncpy(s_name, name, sizeof(s_name) - 1);
    s_has_name = true;
}

static void test_a_sent_name_is_stored(void)
{
    store("Kitchen");
    portal_ensure_device_name(1, "Desk Lamp");
    TEST_ASSERT_EQUAL_STRING("Desk Lamp", s_name);
}

static void test_setting_up_again_keeps_the_name(void)
{
    /* /api/provision from the page (no dev_name) and the download-verified
     * callback (NULL) on a lamp that already has a name. */
    store("Kitchen");
    portal_ensure_device_name(1, NULL);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("Kitchen", s_name,
        "setting the lamp up again renamed it");
    portal_ensure_device_name(1, "");
    TEST_ASSERT_EQUAL_STRING("Kitchen", s_name);
    TEST_ASSERT_EQUAL_INT(0, s_writes);
}

static void test_no_name_gets_the_mac_default_never_smart_lamp(void)
{
    portal_ensure_device_name(1, NULL);
    TEST_ASSERT_EQUAL_STRING("Alurix Smart Lamp Kit ABCD", s_name);

    setUp();
    store("");   /* an empty stored name is no name */
    portal_ensure_device_name(1, "");
    TEST_ASSERT_EQUAL_STRING("Alurix Smart Lamp Kit ABCD", s_name);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_sent_name_is_stored);
    RUN_TEST(test_setting_up_again_keeps_the_name);
    RUN_TEST(test_no_name_gets_the_mac_default_never_smart_lamp);
    return UNITY_END();
}
