// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — WiFi Reconnect Unit Tests
 * BUG-174: duplicate reconnect_task guard
 * BUG-175: s_backoff_ms sticky after transient outage
 */
#define HOST_NVS_FULL_MOCK
#include "unity.h"
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>


typedef const char* esp_event_base_t;
#define WIFI_EVENT "WIFI_EVENT"
#define IP_EVENT "IP_EVENT"

#define WIFI_EVENT_STA_START 0
#define WIFI_EVENT_STA_CONNECTED 1
#define WIFI_EVENT_STA_DISCONNECTED 2

#define IP_EVENT_STA_GOT_IP 0
#define ESP_EVENT_ANY_ID -1

typedef struct { uint32_t addr; } esp_ip4_addr_t;
typedef struct { esp_ip4_addr_t ip; esp_ip4_addr_t netmask; esp_ip4_addr_t gw; } esp_netif_ip_info_t;
typedef struct { struct { struct { esp_ip4_addr_t ip4; } u_addr; int type; } ip; } esp_netif_dns_info_t;
#define ESP_IPADDR_TYPE_V4 1
#define ESP_NETIF_DNS_MAIN 0
typedef struct { esp_netif_ip_info_t ip_info; } ip_event_got_ip_t;
#define IPSTR "%lu.%lu.%lu.%lu"
#define IP2STR(a) (unsigned long)((a)->addr & 0xFF), (unsigned long)(((a)->addr >> 8) & 0xFF), (unsigned long)(((a)->addr >> 16) & 0xFF), (unsigned long)(((a)->addr >> 24) & 0xFF)

typedef struct { uint8_t reason; } wifi_event_sta_disconnected_t;

typedef void* TaskHandle_t;
typedef uint32_t TickType_t;
#define portTICK_PERIOD_MS 1
#define pdMS_TO_TICKS(ms) (ms)

static int s_task_create_count = 0;
static int s_wifi_connect_count = 0;
static TaskHandle_t s_last_handle_written = NULL;
typedef void (*TaskFunc_t)(void*);
static TaskFunc_t s_last_task_func = NULL;
static bool s_run_task_synchronously = true;

static int xTaskCreate(TaskFunc_t func, const char *name, uint32_t stack,
                       void *param, int prio, TaskHandle_t *handle_out) {
    (void)name; (void)stack; (void)param; (void)prio;
    s_task_create_count++;
    s_last_task_func = func;
    if (handle_out) {
        *handle_out = (TaskHandle_t)1;  /* non-NULL sentinel */
        s_last_handle_written = *handle_out;
    }
    if (s_run_task_synchronously && func) {
        func(param);  /* run task inline for deterministic test */
    }
    return 1; /* pdPASS */
}

static void vTaskDelete(TaskHandle_t h) { (void)h; }
/* CW-05: total time the code under test asked to wait. */
static uint32_t s_delay_total_ms = 0;
static void vTaskDelay(TickType_t t) { s_delay_total_ms += t; }

#define ESP_LOGI(tag, fmt, ...) ((void)0)
#define ESP_LOGW(tag, fmt, ...) ((void)0)
#define ESP_LOGE(tag, fmt, ...) ((void)0)

/* Wi-Fi types come from the shared mock rather than being re-declared here.
 * wifi_manager.c now calls lamp_wifi_sta_reassert(), and lamp_wifi.h pulls in
 * the real mock — two competing definitions of wifi_config_t would collide.
 * Keeping one definition is the same point BUG-204 was about. */
#include "esp_wifi_types.h"

typedef int wifi_mode_t;
#define WIFI_MODE_STA 1
#define WIFI_MODE_APSTA 2
/* Only the field wifi_manager.c touches. The real macro sets it from
 * CONFIG_ESP_WIFI_STA_DISCONNECTED_PM_ENABLE, which ESP-IDF defaults to y;
 * the stub starts true so the test proves wifi_manager_init() clears it
 * rather than inheriting a false. */
typedef struct { bool sta_disconnected_pm; } wifi_init_config_t;
#define WIFI_INIT_CONFIG_DEFAULT() { .sta_disconnected_pm = true }
typedef struct { bool ssid; bool bssid; int channel; bool show_hidden; } wifi_scan_config_t;
/* wifi_ap_record_t comes from the shared mock (esp_wifi_types.h) too. */
typedef int wifi_interface_t;
#define WIFI_IF_STA 0
#define WIFI_IF_AP 1

/* BUG-338: record the config esp_wifi_init() received. */
static wifi_init_config_t s_wifi_init_cfg = { .sta_disconnected_pm = true };
static esp_err_t esp_wifi_init(wifi_init_config_t *c) { s_wifi_init_cfg = *c; return ESP_OK; }
static esp_err_t esp_wifi_set_mode(wifi_mode_t m) { (void)m; return ESP_OK; }
static esp_err_t esp_wifi_set_config(wifi_interface_t i, wifi_config_t *c) { (void)i;(void)c; return ESP_OK; }
static esp_err_t esp_wifi_get_config(wifi_interface_t i, wifi_config_t *c) { (void)i; memset(c, 0, sizeof(*c)); return ESP_OK; }
/* Wi-Fi power save (BUG-302): stateful, so the policy is testable. The
 * real esp_wifi_restore() resets the mode to the driver default; mimic that
 * so a test can prove the policy is re-applied on the self-heal path. */
typedef enum { WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM } wifi_ps_type_t;
static wifi_ps_type_t s_wifi_ps_mode = WIFI_PS_MIN_MODEM;
static int s_wifi_ps_calls = 0;
static int s_wifi_restore_count = 0;
static esp_err_t esp_wifi_set_ps(wifi_ps_type_t ps) { s_wifi_ps_mode = ps; s_wifi_ps_calls++; return ESP_OK; }
static esp_err_t esp_wifi_restore(void) { s_wifi_restore_count++; s_wifi_ps_mode = WIFI_PS_MIN_MODEM; return ESP_OK; }
static esp_err_t esp_wifi_start(void) { return ESP_OK; }
static esp_err_t esp_wifi_connect(void) { s_wifi_connect_count++; return ESP_OK; }
static esp_err_t esp_wifi_scan_start(wifi_scan_config_t *c, bool b) { (void)c;(void)b; return ESP_OK; }
static esp_err_t esp_wifi_scan_get_ap_num(uint16_t *n) { *n=0; return ESP_OK; }
static esp_err_t esp_wifi_scan_get_ap_records(uint16_t *n, wifi_ap_record_t *r) { (void)n;(void)r; return ESP_OK; }

static esp_err_t esp_event_loop_create_default(void) { return ESP_OK; }
typedef void* esp_event_handler_instance_t;
static esp_err_t esp_event_handler_instance_register(esp_event_base_t b, int32_t id,
    void *h, void *a, void *i) { (void)b;(void)id;(void)h;(void)a;(void)i; return ESP_OK; }

typedef void* esp_netif_t;
static esp_err_t esp_netif_init(void) { return ESP_OK; }
static esp_netif_t esp_netif_create_default_wifi_sta(void) { return NULL; }
static esp_netif_t esp_netif_create_default_wifi_ap(void) { return NULL; }
static int s_dhcpc_stop_calls = 0;
static int s_set_ip_info_calls = 0;
static uint32_t esp_ip4addr_aton(const char *str) {
    if (!str || str[0] == '\0') return 0xFFFFFFFFUL;
    unsigned int a, b, c, d;
    char tail;
    if (sscanf(str, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) return 0xFFFFFFFFUL;
    if (a > 255 || b > 255 || c > 255 || d > 255) return 0xFFFFFFFFUL;
    return (uint32_t)(a | (b << 8) | (c << 16) | (d << 24));
}
static esp_err_t esp_netif_dhcpc_stop(esp_netif_t netif) { (void)netif; s_dhcpc_stop_calls++; return ESP_OK; }
static esp_err_t esp_netif_set_ip_info(esp_netif_t netif, const esp_netif_ip_info_t *ip_info) { (void)netif; (void)ip_info; s_set_ip_info_calls++; return ESP_OK; }
static esp_err_t esp_netif_set_dns_info(esp_netif_t netif, int type, esp_netif_dns_info_t *dns) { (void)netif; (void)type; (void)dns; return ESP_OK; }

typedef int esp_mac_type_t;
#define ESP_MAC_WIFI_STA 0
static esp_err_t esp_read_mac(uint8_t *m, esp_mac_type_t t) { (void)t; memset(m,0,6); return ESP_OK; }

typedef struct { const char *key; const char *value; } mdns_txt_item_t;
static esp_err_t mdns_init(void) { return ESP_OK; }
static esp_err_t mdns_hostname_set(const char *h) { (void)h; return ESP_OK; }
static esp_err_t mdns_instance_name_set(const char *n) { (void)n; return ESP_OK; }
static esp_err_t mdns_service_add(const char *a, const char *b, const char *c,
    uint16_t p, mdns_txt_item_t *t, size_t s) { (void)a;(void)b;(void)c;(void)p;(void)t;(void)s; return ESP_OK; }

typedef void* esp_partition_t;
typedef int esp_partition_type_t;
typedef int esp_partition_subtype_t;
#define ESP_PARTITION_TYPE_APP 0
#define ESP_PARTITION_SUBTYPE_APP_FACTORY 0
static const esp_partition_t* esp_partition_find_first(esp_partition_type_t t,
    esp_partition_subtype_t s, const char *l) { (void)t;(void)s;(void)l; return NULL; }
static esp_err_t esp_ota_set_boot_partition(const esp_partition_t *p) { (void)p; return ESP_OK; }

static int s_restart_count = 0;
static void esp_restart(void) { s_restart_count++; }

static int s_led_pattern = -1;

static void event_log_write(const char *tag, const char *fmt, ...) { (void)tag;(void)fmt; }
/* BUG-355: the GOT_IP handler now offers the update client its boot check.
 * Counted, not exercised — the policy behind it is test_fw_update_policy. */
static int s_network_ready_calls = 0;
void fw_update_on_network_ready(void) { s_network_ready_calls++; }
static int s_demo_stop_calls = 0;
void demo_animation_stop(void) { s_demo_stop_calls++; }
static esp_err_t effects_engine_stop(void) { return ESP_OK; }
static esp_err_t effects_engine_start(void) { return ESP_OK; }
/* BUG-361: the unprovisioned branch starts the captive DNS server. */
esp_err_t dns_server_start(void) { return ESP_OK; }

#define NVS_NS_WIFI_CREDS    "wifi_creds"
#define NVS_NS_DEVICE_CONFIG "dev_config"
#define NVS_KEY_WIFI_SSID    "ssid"
#define NVS_KEY_WIFI_PASS    "pass"
#define NVS_KEY_FIRST_CONNECT "first_conn"
#define NVS_KEY_CONN_ERROR   "conn_err"
#define NVS_KEY_STATIC_IP_EN "static_ip_en"
#define NVS_KEY_STATIC_IP    "static_ip"
#define NVS_KEY_NETMASK      "netmask"
#define NVS_KEY_GATEWAY      "gateway"
#define NVS_KEY_DNS          "dns" 

#define CONFIG_SMARTLAMP_TEST_API 0
#define CONFIG_SMARTLAMP_WIFI_MODEM_SLEEP 0

#include "../../../custom-wifi/src/wifi_manager.c"

static uint8_t s_mock_static_ip_en = 0;
static const char *s_mock_ssid = "";
static const char *s_mock_static_ip = "";
static const char *s_mock_netmask = "";
static const char *s_mock_gateway = "";

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h) {
    (void)ns; (void)mode;
    if (h) *h = 1;
    return ESP_OK;
}
void nvs_close(nvs_handle_t h) { (void)h; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }

void status_led_set_pattern(status_led_pattern_t p) { s_led_pattern = (int)p; }
esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v) {
    (void)h;
    if (k && strcmp(k, NVS_KEY_STATIC_IP_EN) == 0) { *v = s_mock_static_ip_en; return ESP_OK; }
    *v = 0;
    return ESP_OK;
}
/* CW-08: the last value written to each flag wifi_manager owns (-1 = never). */
static int s_nvs_provisioned = -1;
static int s_nvs_first_conn = -1;
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) {
    (void)h;
    if (strcmp(k, NVS_KEY_PROVISIONED) == 0) s_nvs_provisioned = v;
    if (strcmp(k, NVS_KEY_FIRST_CONNECT) == 0) s_nvs_first_conn = v;
    return ESP_OK;
}
esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *l) {
    (void)h;
    if (!v || !l || *l == 0) return ESP_OK;
    const char *src = "";
    if (k && strcmp(k, NVS_KEY_WIFI_SSID) == 0) src = s_mock_ssid;
    else if (k && strcmp(k, NVS_KEY_STATIC_IP) == 0) src = s_mock_static_ip;
    else if (k && strcmp(k, NVS_KEY_NETMASK) == 0) src = s_mock_netmask;
    else if (k && strcmp(k, NVS_KEY_GATEWAY) == 0) src = s_mock_gateway;
    strncpy(v, src, *l - 1);
    v[*l - 1] = '\0';
    return ESP_OK;
}
esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v) { (void)h; (void)k; (void)v; return ESP_OK; }
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k) { (void)h; (void)k; return ESP_OK; }


static void reset_state(void) {
    s_backoff_ms = 2000;
    s_reconnect_handle = NULL;
    s_task_create_count = 0;
    s_wifi_connect_count = 0;
    s_is_first_boot = false;
    s_first_boot_retry_count = 0;
    s_run_task_synchronously = true;
    s_no_ap_found_count = 0;
    s_wifi_ps_mode = WIFI_PS_MIN_MODEM;
    s_wifi_ps_calls = 0;
    s_wifi_restore_count = 0;
    s_dhcpc_stop_calls = 0;
    s_set_ip_info_calls = 0;
    s_mock_static_ip_en = 0;
    s_mock_ssid = "";
    s_mock_static_ip = "";
    s_mock_netmask = "";
    s_mock_gateway = "";
    s_delay_total_ms = 0;
    s_restart_count = 0;
    s_nvs_provisioned = -1;
    s_nvs_first_conn = -1;
    s_led_pattern = -1;
    s_wifi_connect_count = 0;
}

static void fire_disconnect(void) {
    wifi_event_sta_disconnected_t data = { .reason = 201 };
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &data);
}

static void fire_sta_connected(void) {
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, NULL);
}

static void fire_got_ip(void) {
    ip_event_got_ip_t data = {0};
    wifi_event_handler(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, &data);
}

void setUp(void) {
    reset_state();
    s_sta_provisioned = true;
    s_demo_stop_calls = 0;
}
void tearDown(void) {}

// BUG-174 tests
void test_single_disconnect_spawns_one_task(void) {
    s_run_task_synchronously = true;
    fire_disconnect();
    TEST_ASSERT_EQUAL(1, s_task_create_count);
    TEST_ASSERT_NULL(s_reconnect_handle);
}

void test_rapid_disconnects_no_duplicate_task(void) {
    s_run_task_synchronously = false;
    fire_disconnect();
    TEST_ASSERT_NOT_NULL(s_reconnect_handle);
    fire_disconnect();
    fire_disconnect();
    TEST_ASSERT_EQUAL(1, s_task_create_count);
}

void test_task_cleared_after_completion(void) {
    s_run_task_synchronously = true;
    fire_disconnect();
    TEST_ASSERT_NULL(s_reconnect_handle);
    fire_disconnect();
    TEST_ASSERT_EQUAL(2, s_task_create_count);
}

// BUG-175 tests
void test_backoff_resets_on_sta_connected(void) {
    s_run_task_synchronously = true;
    fire_disconnect();
    TEST_ASSERT_EQUAL(4000, s_backoff_ms);
    fire_sta_connected();
    TEST_ASSERT_EQUAL(2000, s_backoff_ms);
}

void test_backoff_resets_on_got_ip(void) {
    s_run_task_synchronously = true;
    fire_disconnect();
    TEST_ASSERT_EQUAL(4000, s_backoff_ms);
    fire_got_ip();
    TEST_ASSERT_EQUAL(2000, s_backoff_ms);
}

void test_backoff_grows_on_repeated_disconnects(void) {
    s_run_task_synchronously = true;
    fire_disconnect();
    TEST_ASSERT_EQUAL(4000, s_backoff_ms);
    fire_disconnect();
    TEST_ASSERT_EQUAL(8000, s_backoff_ms);
    fire_disconnect();
    TEST_ASSERT_EQUAL(16000, s_backoff_ms);
    fire_disconnect();
    TEST_ASSERT_EQUAL(32000, s_backoff_ms);
}

void test_backoff_caps_at_max(void) {
    s_run_task_synchronously = true;
    for (int i = 0; i < 10; i++) {
        fire_disconnect();
    }
    TEST_ASSERT_LESS_OR_EQUAL(64000, s_backoff_ms);
}

void test_first_boot_uses_fixed_retry_and_stops_demo_on_got_ip(void) {
    /* CW-05: During first-boot credential validation, reconnect_task uses a
     * fixed 4 s interval (~60 s across 15 attempts) instead of doubling backoff
     * up to 64 s (~8 minutes). */
    s_is_first_boot = true;
    s_backoff_ms = 2000;
    s_run_task_synchronously = true;
    fire_disconnect();
    fire_disconnect();
    fire_disconnect();
    TEST_ASSERT_EQUAL(2000, s_backoff_ms);

    /* CW-08 / CW-09: First-boot GOT_IP stops demo animation before the
     * celebration wipe and clears s_is_first_boot. */
    fire_got_ip();
    TEST_ASSERT_FALSE(s_is_first_boot);
    TEST_ASSERT_EQUAL(1, s_demo_stop_calls);

    /* BUG-441 (D11): whoever armed first_conn wrote provisioned with it
     * (wifi_manager_save_and_reboot, the portal's verified download). A write
     * here only ever repaired builds older than #393, which are not migrated:
     * those lamps are reflashed through the portal. */
    TEST_ASSERT_EQUAL(-1, s_nvs_provisioned);
}

void test_unprovisioned_apsta_ignores_sta_disconnect(void) {
    /* CW-04 / CW-08: Unprovisioned APSTA mode sets s_sta_provisioned = false
     * and must not spawn reconnect_task on stray STA_DISCONNECTED events. */
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_init());
    TEST_ASSERT_FALSE(wifi_manager_is_provisioned());
    s_task_create_count = 0;
    fire_disconnect();
    TEST_ASSERT_EQUAL(0, s_task_create_count);
}

void test_unprovisioned_sta_start_neither_connects_nor_touches_the_led(void) {
    /* CW-09: the setup AP runs APSTA so /api/wifi/scan has a station, and
     * esp_wifi_start() posts STA_START. Before the fix the handler connected
     * that empty station and set SLOW_BLINK over the AP's FAST_BLINK. */
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_init());
    TEST_ASSERT_FALSE(wifi_manager_is_provisioned());
    s_wifi_connect_count = 0;
    s_led_pattern = -1;
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_START, NULL);
    TEST_ASSERT_EQUAL(0, s_wifi_connect_count);
    TEST_ASSERT_EQUAL(-1, s_led_pattern);
}

void test_provisioned_sta_start_still_connects(void) {
    /* The gate above must not reach a provisioned lamp. */
    s_sta_provisioned = true;
    wifi_event_handler(NULL, WIFI_EVENT, WIFI_EVENT_STA_START, NULL);
    TEST_ASSERT_EQUAL(1, s_wifi_connect_count);
}

void test_first_boot_retries_fit_the_60s_window(void) {
    /* CW-05 REQ §5.2: after new credentials, 15 failed attempts send the lamp
     * back to the setup portal "~60 seconds" later. The doubling backoff made
     * that 2+4+8+16+32+64*9 = 638 s of waiting alone. */
    s_is_first_boot = true;
    s_run_task_synchronously = true;
    for (int i = 1; i < MAX_FIRST_BOOT_RETRIES; i++) {
        fire_disconnect();
        TEST_ASSERT_EQUAL_MESSAGE(0, s_restart_count, "fell back before the 15th failure");
    }
    TEST_ASSERT_LESS_OR_EQUAL_UINT32(60000, s_delay_total_ms);
    fire_disconnect();
    TEST_ASSERT_EQUAL(1, s_restart_count);
}

void test_working_lamp_never_falls_back_to_setup(void) {
    /* A router outage at home must never drop a lamp that has connected
     * before into setup mode: only the boot right after a credential save
     * (first_conn=1) counts failures. */
    s_is_first_boot = false;
    s_run_task_synchronously = true;
    for (int i = 0; i < 200; i++) {
        fire_disconnect();
    }
    TEST_ASSERT_EQUAL(0, s_restart_count);
    TEST_ASSERT_LESS_OR_EQUAL(64000, s_backoff_ms);
}

void test_save_and_reboot_marks_device_provisioned(void) {
    /* CW-08: credentials saved through custom-wifi's own /setup must leave
     * the portal's footprint, dev_config/provisioned=1, or main.c boots the
     * demo animation instead of the effects engine on every later boot. */
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_save_and_reboot("HomeNet", "password1"));
    TEST_ASSERT_EQUAL(1, s_nvs_provisioned);
    TEST_ASSERT_EQUAL(1, s_nvs_first_conn);
    TEST_ASSERT_EQUAL(1, s_restart_count);
}

// BUG-302 tests — modem power save is off on a mains-powered lamp
void test_modem_sleep_off_at_wifi_init(void) {
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_init());
    TEST_ASSERT_GREATER_OR_EQUAL(1, s_wifi_ps_calls);
    TEST_ASSERT_EQUAL(WIFI_PS_NONE, s_wifi_ps_mode);
}

/* BUG-338: the unprovisioned AP runs APSTA with a station that never
 * connects. ESP-IDF's disconnected-STA power save (default y) lets the radio
 * doze exactly while a phone joins the AP, and BUG-324 measured that breaking
 * phone setup on the portal. sdkconfig.defaults carries =n; this proves the
 * runtime field is cleared on the config esp_wifi_init() receives, which is
 * what holds if a future coexistence dependency selects the option back on.
 * Note that WIFI_PS_NONE (the BUG-302 test above) does not cover this regime. */
void test_sta_disconnected_pm_cleared_at_wifi_init(void) {
    s_wifi_init_cfg.sta_disconnected_pm = true;
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_init());
    TEST_ASSERT_FALSE(s_wifi_init_cfg.sta_disconnected_pm);
}

void test_modem_sleep_off_reapplied_after_driver_restore(void) {
    /* Nine NO_AP_FOUND in a row, then the tenth: esp_wifi_restore() wipes the
     * driver state (the stub resets the mode to MIN_MODEM like the real one),
     * and the policy must be put back before esp_wifi_start(). */
    s_no_ap_found_count = 9;
    s_wifi_ps_mode = WIFI_PS_NONE;
    fire_disconnect();
    TEST_ASSERT_EQUAL(1, s_wifi_restore_count);
    TEST_ASSERT_EQUAL(WIFI_PS_NONE, s_wifi_ps_mode);
}

void test_invalid_static_ip_in_nvs_falls_back_to_dhcp(void) {
    /* CW-10: malformed static IP in NVS must not stop DHCP or apply IPADDR_NONE */
    s_mock_ssid = "TestNet";
    s_mock_static_ip_en = 1;
    s_mock_static_ip = "999.1.1.1";
    s_mock_netmask = "255.255.255.0";
    s_mock_gateway = "192.168.1.1";
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_init());
    TEST_ASSERT_EQUAL(0, s_dhcpc_stop_calls);
    TEST_ASSERT_EQUAL(0, s_set_ip_info_calls);
}

void test_unset_or_broadcast_static_fields_in_nvs_fall_back_to_dhcp(void) {
    /* CW-10: 0.0.0.0 is "unset" and 255.255.255.255 is what esp_ip4addr_aton()
     * returns for garbage (IPADDR_NONE) — neither may stop DHCP. */
    s_mock_ssid = "TestNet";
    s_mock_static_ip_en = 1;
    s_mock_static_ip = "192.168.1.50";
    s_mock_netmask = "255.255.255.0";
    s_mock_gateway = "0.0.0.0";
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_init());
    TEST_ASSERT_EQUAL(0, s_dhcpc_stop_calls);

    s_mock_gateway = "192.168.1.1";
    s_mock_netmask = "255.255.255.255";
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_init());
    TEST_ASSERT_EQUAL(0, s_dhcpc_stop_calls);
    TEST_ASSERT_EQUAL(0, s_set_ip_info_calls);
}

void test_valid_static_ip_in_nvs_stops_dhcp_and_sets_ip(void) {
    s_mock_ssid = "TestNet";
    s_mock_static_ip_en = 1;
    s_mock_static_ip = "192.168.1.50";
    s_mock_netmask = "255.255.255.0";
    s_mock_gateway = "192.168.1.1";
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_init());
    TEST_ASSERT_EQUAL(1, s_dhcpc_stop_calls);
    TEST_ASSERT_EQUAL(1, s_set_ip_info_calls);
}

int main(void) {
    UNITY_BEGIN();
    RUN_TEST(test_single_disconnect_spawns_one_task);
    RUN_TEST(test_rapid_disconnects_no_duplicate_task);
    RUN_TEST(test_task_cleared_after_completion);
    RUN_TEST(test_backoff_resets_on_sta_connected);
    RUN_TEST(test_backoff_resets_on_got_ip);
    RUN_TEST(test_backoff_grows_on_repeated_disconnects);
    RUN_TEST(test_backoff_caps_at_max);
    RUN_TEST(test_first_boot_uses_fixed_retry_and_stops_demo_on_got_ip);
    RUN_TEST(test_unprovisioned_apsta_ignores_sta_disconnect);
    RUN_TEST(test_unprovisioned_sta_start_neither_connects_nor_touches_the_led);
    RUN_TEST(test_provisioned_sta_start_still_connects);
    RUN_TEST(test_first_boot_retries_fit_the_60s_window);
    RUN_TEST(test_working_lamp_never_falls_back_to_setup);
    RUN_TEST(test_save_and_reboot_marks_device_provisioned);
    RUN_TEST(test_modem_sleep_off_at_wifi_init);
    RUN_TEST(test_sta_disconnected_pm_cleared_at_wifi_init);
    RUN_TEST(test_modem_sleep_off_reapplied_after_driver_restore);
    RUN_TEST(test_invalid_static_ip_in_nvs_falls_back_to_dhcp);
    RUN_TEST(test_unset_or_broadcast_static_fields_in_nvs_fall_back_to_dhcp);
    RUN_TEST(test_valid_static_ip_in_nvs_stops_dhcp_and_sets_ip);
    return UNITY_END();
}
