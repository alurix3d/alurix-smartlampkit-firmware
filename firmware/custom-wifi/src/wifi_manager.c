// SPDX-License-Identifier: GPL-3.0-only
#include "wifi_manager.h"
#include "dns_server.h"
#include "fw_update_check.h"
#include "status_led.h"
#include "lamp_nvs.h"
#include "lamp_wifi.h"
#include "lamp_err_str.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "mdns.h"
#include "event_log.h"
#include "effects_engine.h"
#include "demo_animation.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "wifi_manager";

#ifndef IPADDR_NONE
#define IPADDR_NONE ((uint32_t)0xFFFFFFFFUL)
#endif

/* =========================================================================
 * Module state
 * ========================================================================= */
static bool s_is_first_boot = false;   /* set from NVS at init */
static bool s_sta_provisioned = true;  /* true in STA mode, false in unprovisioned APSTA mode (CW-04, CW-09) */

#define MAX_FIRST_BOOT_RETRIES     15    /* 1 initial + 14 retries * 4s = ~60s total (REQ §5.2, CW-05) */
#define FIRST_BOOT_RETRY_DELAY_MS  4000
static uint32_t s_first_boot_retry_count = 0;

/* Callback registered by main.c for first-connect animation */
static wifi_manager_first_connect_cb_t s_first_connect_cb  = NULL;
static void    *s_first_connect_strip    = NULL;
static uint16_t s_first_connect_num_leds = 0;

/* =========================================================================
 * Helpers
 * ========================================================================= */

/** Read first_connect and conn_error flags from NVS. */
static bool read_first_boot_flag(void)
{
    nvs_handle_t h;
    uint8_t val = 0;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY_FIRST_CONNECT, &val);
        nvs_close(h);
    }
    return (val == 1);
}

/** Clear first_connect flag (called after success or before factory reset). */
static void clear_first_boot_flag(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY_FIRST_CONNECT, 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

/** Write conn_error=1 so the setup portal can show an error banner. */
static void set_conn_error_flag(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY_CONN_ERROR, 1);
        nvs_commit(h);
        nvs_close(h);
    }
}

/** Erase Wi-Fi credentials then reboot to factory (setup portal). */
static void factory_fallback(void)
{
    ESP_LOGW(TAG, "First-boot Wi-Fi connection failed — rebooting to setup portal");
    event_log_write("wifi", "First-boot failed — rebooting to Setup Portal");

    /* Mark the error for the setup portal banner */
    set_conn_error_flag();
    clear_first_boot_flag();

    /* Erase saved credentials so the portal starts clean */
    nvs_handle_t h;
    if (nvs_open(NVS_NS_WIFI_CREDS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, NVS_KEY_WIFI_SSID);
        nvs_erase_key(h, NVS_KEY_WIFI_PASS);
        nvs_commit(h);
        nvs_close(h);
    }

    /* Point boot back at the factory partition (setup portal) */
    const esp_partition_t *factory = esp_partition_find_first(
        ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, NULL);
    if (factory) {
        esp_ota_set_boot_partition(factory);
    }

    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
}



/* =========================================================================
 * Wi-Fi power-save policy (BUG-302)
 * ========================================================================= */
/* The lamp is mains-powered, so modem sleep buys nothing and costs a lot at
 * the edge of coverage: on the HIL bench a -75 dBm link measured 186 ms p50 /
 * 2.1 s p95 / 5.5 s max ping latency with WIFI_PS_MIN_MODEM and 8.8 ms p50 /
 * 43 ms p95 / 0.47 s max with power save off — the difference between a
 * lamp that answers Home Assistant and mDNS promptly and one that goes
 * "unavailable" for seconds at a time. Re-enable via
 * CONFIG_SMARTLAMP_WIFI_MODEM_SLEEP (Kconfig) if a battery variant ever
 * needs it. Must be re-applied after esp_wifi_restore(), which resets it. */
static void apply_modem_sleep_policy(void)
{
#if CONFIG_SMARTLAMP_WIFI_MODEM_SLEEP
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#else
    esp_wifi_set_ps(WIFI_PS_NONE);
#endif
}

/* =========================================================================
 * Wi-Fi event handler
 * ========================================================================= */
static uint32_t s_backoff_ms = 2000;
static TaskHandle_t s_reconnect_handle = NULL;  /* BUG-174: guard against duplicate tasks */
static uint32_t s_no_ap_found_count = 0;        /* consecutive NO_AP_FOUND streak */

static void reconnect_task(void *arg) {
    uint32_t delay_ms = s_is_first_boot ? FIRST_BOOT_RETRY_DELAY_MS : s_backoff_ms;
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    ESP_LOGI(TAG, "Attempting Wi-Fi reconnect (backoff: %lu ms)...", (unsigned long)delay_ms);
    esp_wifi_connect();
    
    /* Cap backoff at 60 seconds to prevent getting permanently stuck.
     * During first-boot validation (CW-05), keep retries at a fixed 4s
     * cadence so 15 attempts complete within the ~60s REQ §5.2 window. */
    if (!s_is_first_boot && s_backoff_ms < 60000) {
        s_backoff_ms *= 2;
    }
    s_reconnect_handle = NULL;  /* BUG-174: allow next disconnect to spawn a fresh task */
    vTaskDelete(NULL);
}

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        if (!s_sta_provisioned) {
            /* CW-09: Unprovisioned APSTA mode brings up the STA radio only for
             * /api/wifi/scan. Do not auto-connect or overwrite FAST_BLINK. */
            return;
        }
        status_led_set_pattern(STATUS_LED_SLOW_BLINK);
        esp_wifi_connect();

    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        /* BUG-175: reset backoff when AP association succeeds, not just after DHCP */
        s_backoff_ms = 2000;
        s_no_ap_found_count = 0;
        ESP_LOGI(TAG, "Associated with AP — backoff reset");
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (!s_sta_provisioned) {
            /* CW-09: Ignore STA disconnect events in unprovisioned APSTA mode
             * so we never clobber FAST_BLINK, spawn reconnect_task, or call
             * esp_wifi_restore() on the active softAP. */
            return;
        }

        /* On first boot: count retries and fall back to setup portal if exceeded */
        if (s_is_first_boot) {
            s_first_boot_retry_count++;
            ESP_LOGW(TAG, "First-boot connection attempt %lu/%d failed",
                     (unsigned long)s_first_boot_retry_count, MAX_FIRST_BOOT_RETRIES);
            if (s_first_boot_retry_count >= MAX_FIRST_BOOT_RETRIES) {
                ESP_LOGE(TAG, "First-boot max retries exceeded — rebooting to setup portal");
                factory_fallback();  /* Sets conn_err=1, erases creds, reboots */
                return;              /* Never reached */
            }
        }

        wifi_event_sta_disconnected_t* disconnected = (wifi_event_sta_disconnected_t*) event_data;
        ESP_LOGW(TAG, "Disconnected from AP (Reason: %d), scheduling retry...", disconnected->reason);
        event_log_write("wifi", "STA Disconnected (Reason: %d), retrying", disconnected->reason);

        /* Self-heal stale driver state: the Wi-Fi driver persists BSSID/
         * channel hints and an AP cache in NVS. If the recorded AP (e.g. a
         * specific mesh node) disappears, every targeted scan fails with
         * NO_AP_FOUND even though the SSID is on air — an unrecoverable
         * retry loop without this. Tiered response:
         *   5 consecutive NO_AP_FOUND  → drop BSSID/channel pin, all-channel scan
         *  10 consecutive NO_AP_FOUND  → esp_wifi_restore() (clears driver NVS),
         *                               re-apply credentials */
        if (disconnected->reason == WIFI_REASON_NO_AP_FOUND) {
            s_no_ap_found_count++;
            if (s_no_ap_found_count == 5) {
                wifi_config_t heal_cfg;
                if (esp_wifi_get_config(WIFI_IF_STA, &heal_cfg) == ESP_OK) {
                    /* Clears the BSSID/channel pin and re-asserts PMF/SAE and
                     * all-channel scanning — see lamp_wifi.h (BUG-204). */
                    lamp_wifi_sta_reassert(&heal_cfg);
                    esp_wifi_set_config(WIFI_IF_STA, &heal_cfg);
                    ESP_LOGW(TAG, "%lu consecutive NO_AP_FOUND — cleared BSSID/channel pin, forcing all-channel scan",
                             (unsigned long)s_no_ap_found_count);
                    event_log_write("wifi", "Cleared stale BSSID/channel pin after repeated NO_AP_FOUND");
                }
            } else if (s_no_ap_found_count == 10) {
                wifi_config_t heal_cfg;
                bool have_cfg = (esp_wifi_get_config(WIFI_IF_STA, &heal_cfg) == ESP_OK);
                ESP_LOGW(TAG, "%lu consecutive NO_AP_FOUND — resetting Wi-Fi driver NVS state (esp_wifi_restore)",
                         (unsigned long)s_no_ap_found_count);
                event_log_write("wifi", "Wi-Fi driver state reset after repeated NO_AP_FOUND");
                esp_wifi_restore();
                if (have_cfg) {
                    /* esp_wifi_restore() wiped the driver's copy; re-apply the
                     * policy on the way back in — see lamp_wifi.h (BUG-204). */
                    lamp_wifi_sta_reassert(&heal_cfg);
                    esp_wifi_set_config(WIFI_IF_STA, &heal_cfg);
                }
                /* esp_wifi_restore() also resets the power-save mode. */
                apply_modem_sleep_policy();
                esp_wifi_start();
            }
        } else {
            s_no_ap_found_count = 0;
        }
        
        status_led_set_pattern(STATUS_LED_SLOW_BLINK);
        /* BUG-174: guard against duplicate reconnect tasks on rapid disconnect events */
        if (s_reconnect_handle == NULL) {
            xTaskCreate(reconnect_task, "wifi_reconnect", 2048, NULL, 5, &s_reconnect_handle);
        }

    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        s_backoff_ms = 2000; /* Reset backoff on success */
        s_first_boot_retry_count = 0;
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        status_led_set_pattern(STATUS_LED_OFF);

        /* BUG-355: a boot that restored an update offer owes one check now
         * (no-op on every other boot). Only spawns a task, like the
         * reconnect path above — nothing network-heavy runs on sys_evt. */
        fw_update_on_network_ready();

        if (s_is_first_boot) {
            /* Stop the unprovisioned demo animation (CW-08) before any
             * celebration wipe or normal effects rendering. */
            demo_animation_stop();

            /* Play the first-connection celebration wipe */
            if (s_first_connect_cb && s_first_connect_strip) {
                ESP_LOGI(TAG, "First boot success — playing celebration wipe");
                event_log_write("wifi", "First-boot Wi-Fi success — playing celebration");

                /* Stop the effects engine render task so it doesn't fight
                 * the wipe animation for the LED strip handle. */
                effects_engine_stop();
                s_first_connect_cb(s_first_connect_strip, s_first_connect_num_leds);
                effects_engine_start();
            }

            /* Clear the flag so this never triggers again on future boots */
            clear_first_boot_flag();
            s_is_first_boot = false;
        } else {
            event_log_write("wifi", "STA Got IP (connected)");
        }
    }
}

/* =========================================================================
 * Public API — callback registration
 * ========================================================================= */
void wifi_manager_set_on_first_connect(wifi_manager_first_connect_cb_t cb,
                                       void *led_strip, uint16_t num_leds)
{
    s_first_connect_cb       = cb;
    s_first_connect_strip    = led_strip;
    s_first_connect_num_leds = num_leds;
}

bool wifi_manager_is_provisioned(void)
{
    return s_sta_provisioned;
}

/* =========================================================================
 * Public API — init
 * ========================================================================= */
esp_err_t wifi_manager_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    /* BUG-338: no modem sleep while the station interface is disconnected.
     * The unprovisioned AP runs APSTA with a station that never connects, and
     * the radio dozing in that state breaks phone joins (BUG-324, measured on
     * the portal). CONFIG_ESP_WIFI_STA_DISCONNECTED_PM_ENABLE=n in
     * sdkconfig.defaults is the shipped setting; clearing the field here holds
     * even if a future coexistence dependency selects the option back on.
     * esp_wifi_set_ps(WIFI_PS_NONE) below does not cover this regime: it
     * governs the connected station only. */
    cfg.sta_disconnected_pm = false;
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    apply_modem_sleep_policy();

    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                        &wifi_event_handler, NULL, NULL);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                        &wifi_event_handler, NULL, NULL);

    /* Check first-boot flag before we start the radio */
    s_is_first_boot = read_first_boot_flag();
    if (s_is_first_boot) {
        ESP_LOGI(TAG, "First-boot mode detected");
    }

    /* Read NVS credentials */
    nvs_handle_t nvs_handle;
    char ssid[33] = {0};
    char pass[65] = {0};
    size_t ssid_len = sizeof(ssid);
    size_t pass_len = sizeof(pass);

    bool provisioned = false;
    if (nvs_open(NVS_NS_WIFI_CREDS, NVS_READONLY, &nvs_handle) == ESP_OK) {
        if (nvs_get_str(nvs_handle, NVS_KEY_WIFI_SSID, ssid, &ssid_len) == ESP_OK
            && strlen(ssid) > 0) {
            nvs_get_str(nvs_handle, NVS_KEY_WIFI_PASS, pass, &pass_len);
            provisioned = true;
        }
        nvs_close(nvs_handle);
    }

    /* CI test-api build: the debug-credential seed runs from app_main()
     * (test_api_seed.h) before the boot branch is chosen, so the credentials
     * it writes are already in NVS by the time this reads them (BUG-301). */

    s_sta_provisioned = provisioned;
    if (provisioned) {
        ESP_LOGI(TAG, "Provisioned. Starting STA mode for SSID: %s", ssid);
        esp_netif_t *sta_netif = esp_netif_create_default_wifi_sta();

        /* Apply static IP configuration if enabled in NVS */
        uint8_t static_ip_en = 0;
        char static_ip_str[32] = {0};
        char netmask_str[32] = {0};
        char gateway_str[32] = {0};
        char dns_str[32] = {0};
        nvs_handle_t ip_nvs;
        if (nvs_open(NVS_NS_WIFI_CREDS, NVS_READONLY, &ip_nvs) == ESP_OK) {
            nvs_get_u8(ip_nvs, NVS_KEY_STATIC_IP_EN, &static_ip_en);
            size_t len;
            len = sizeof(static_ip_str); nvs_get_str(ip_nvs, NVS_KEY_STATIC_IP, static_ip_str, &len);
            len = sizeof(netmask_str);   nvs_get_str(ip_nvs, NVS_KEY_NETMASK, netmask_str, &len);
            len = sizeof(gateway_str);   nvs_get_str(ip_nvs, NVS_KEY_GATEWAY, gateway_str, &len);
            len = sizeof(dns_str);       nvs_get_str(ip_nvs, NVS_KEY_DNS, dns_str, &len);
            nvs_close(ip_nvs);
        }

        if (static_ip_en == 1 && strlen(static_ip_str) > 0 && strlen(netmask_str) > 0 && strlen(gateway_str) > 0) {
            esp_netif_ip_info_t ip_info;
            memset(&ip_info, 0, sizeof(ip_info));
            ip_info.ip.addr = esp_ip4addr_aton(static_ip_str);
            ip_info.netmask.addr = esp_ip4addr_aton(netmask_str);
            ip_info.gw.addr = esp_ip4addr_aton(gateway_str);
            if (ip_info.ip.addr != IPADDR_NONE && ip_info.ip.addr != 0 &&
                ip_info.netmask.addr != IPADDR_NONE && ip_info.netmask.addr != 0 &&
                ip_info.gw.addr != IPADDR_NONE && ip_info.gw.addr != 0) {
                esp_netif_dhcpc_stop(sta_netif);
                esp_netif_set_ip_info(sta_netif, &ip_info);

                if (strlen(dns_str) > 0) {
                    uint32_t dns_addr = esp_ip4addr_aton(dns_str);
                    if (dns_addr != IPADDR_NONE && dns_addr != 0) {
                        esp_netif_dns_info_t dns_info;
                        memset(&dns_info, 0, sizeof(dns_info));
                        dns_info.ip.u_addr.ip4.addr = dns_addr;
                        dns_info.ip.type = ESP_IPADDR_TYPE_V4;
                        esp_netif_set_dns_info(sta_netif, ESP_NETIF_DNS_MAIN, &dns_info);
                    }
                }
                ESP_LOGI(TAG, "Static IP configured: %s", static_ip_str);
            } else {
                ESP_LOGW(TAG, "Invalid static IP in NVS — falling back to DHCP");
                event_log_write("wifi", "Invalid static IP in NVS — falling back to DHCP");
            }
        }
        /* Security posture and AP-selection policy both come from the shared
         * helper — see lamp_wifi.h (BUG-204). */
        wifi_config_t wifi_config;
        lamp_wifi_sta_config(&wifi_config, ssid, pass);
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
        ESP_ERROR_CHECK(esp_wifi_start());

        /* mDNS */
        ESP_ERROR_CHECK(mdns_init());
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        char hostname[32];
        snprintf(hostname, sizeof(hostname), "alurix-%02x%02x", mac[4], mac[5]);
        ESP_ERROR_CHECK(mdns_hostname_set(hostname));
        ESP_ERROR_CHECK(mdns_instance_name_set("Alurix Smart Lamp Kit"));

        static char mac_str[18];
        snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        static mdns_txt_item_t txt[] = { {"mac", mac_str} };
        mdns_service_add(NULL, "_alurix", "_tcp", 80, txt, 1);
        mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);

    } else {
        /* Unprovisioned — start AP */
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_WIFI_STA);
        char ap_ssid[32];
        snprintf(ap_ssid, sizeof(ap_ssid), "Alurix-%02X%02X", mac[4], mac[5]);

        ESP_LOGI(TAG, "Unprovisioned. Starting AP mode: %s", ap_ssid);
        event_log_write("wifi", "Unprovisioned — started AP mode");
        esp_netif_create_default_wifi_ap();
        wifi_config_t wifi_config = {
            .ap = {
                .channel = 1,
                .password = "",
                .max_connection = 4,
                .authmode = WIFI_AUTH_OPEN,
            },
        };
        strncpy((char *)wifi_config.ap.ssid, ap_ssid, sizeof(wifi_config.ap.ssid));
        wifi_config.ap.ssid_len = strlen(ap_ssid);

        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
        ESP_ERROR_CHECK(esp_wifi_start());

        /* Captive DNS belongs to the AP and only runs with it (BUG-361). A
         * failure costs the captive-portal pop-up, not the web UI at
         * 192.168.4.1, so it is logged rather than fatal. */
        esp_err_t dns_err = dns_server_start();
        if (dns_err != ESP_OK) {
            char eb[LAMP_ERR_STR_LEN];
            lamp_err_str(dns_err, eb, sizeof(eb));
            ESP_LOGE(TAG, "Captive DNS server failed to start: %s", eb);
            event_log_write("wifi", "Captive DNS start failed: %s", eb);
        }
    }

    return ESP_OK;
}

/* =========================================================================
 * Public API — scan
 * ========================================================================= */
esp_err_t wifi_manager_scan(wifi_scanned_network_t *out_networks,
                            uint16_t max_networks, uint16_t *out_count)
{
    if (!out_networks || !out_count) return ESP_ERR_INVALID_ARG;

    wifi_scan_config_t scan_config = {
        .ssid = 0, .bssid = 0, .channel = 0, .show_hidden = false
    };

    ESP_LOGI(TAG, "Starting Wi-Fi scan...");
    esp_err_t err = esp_wifi_scan_start(&scan_config, true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Scan failed: %d", err);
        return err;
    }

    uint16_t ap_num = 0;
    esp_wifi_scan_get_ap_num(&ap_num);
    wifi_ap_record_t *ap_records = malloc(ap_num * sizeof(wifi_ap_record_t));
    if (!ap_records) return ESP_ERR_NO_MEM;

    esp_wifi_scan_get_ap_records(&ap_num, ap_records);

    /* One row per SSID at its strongest reading, strongest first. Without
     * this a mesh network was listed once per node — and its far node's row
     * sat at -9x dBm near the bottom of the list, below the cap that then
     * silently dropped whatever came after it. */
    *out_count = lamp_wifi_collapse_scan(ap_records, ap_num, out_networks, max_networks);

    free(ap_records);
    return ESP_OK;
}

/* =========================================================================
 * Public API — save and reboot (used from the runtime re-provisioning flow)
 * ========================================================================= */
esp_err_t wifi_manager_save_and_reboot(const char *ssid, const char *password)
{
    nvs_handle_t nvs_handle;
    ESP_ERROR_CHECK(nvs_open(NVS_NS_WIFI_CREDS, NVS_READWRITE, &nvs_handle));
    ESP_ERROR_CHECK(nvs_set_str(nvs_handle, NVS_KEY_WIFI_SSID, ssid));
    nvs_set_str(nvs_handle, NVS_KEY_WIFI_PASS,
                (password && strlen(password) > 0) ? password : "");
    ESP_ERROR_CHECK(nvs_commit(nvs_handle));
    nvs_close(nvs_handle);

    /* Mark as provisioned + first-boot so STA mode and failure-recovery are active */
    nvs_handle_t cfg;
    if (nvs_open(NVS_NS_DEVICE_CONFIG, NVS_READWRITE, &cfg) == ESP_OK) {
        nvs_set_u8(cfg, NVS_KEY_PROVISIONED, 1);
        nvs_set_u8(cfg, NVS_KEY_FIRST_CONNECT, 1);
        nvs_commit(cfg);
        nvs_close(cfg);
    }

    ESP_LOGI(TAG, "Wi-Fi credentials saved. Restarting...");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}
