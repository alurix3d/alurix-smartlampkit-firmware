// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — custom-wifi captive DNS server
 *
 * Runs only while the lamp is unprovisioned and serving its own softAP
 * (wifi_manager_init() starts it; BUG-361). A provisioned lamp has no AP, so
 * a listener here would only put UDP/53 on the home LAN for nothing.
 *
 * The reply bytes come from the shared builder (dns_reply.c), the same one the
 * setup portal uses. This file used to be an older copy of the portal's server
 * that appended the answer to the end of the received datagram — the BUG-321
 * defect, which hands a resolver its own EDNS0 OPT record as the answer — and
 * that also answered non-A queries with NXDOMAIN, used a 128-byte buffer, and
 * bound INADDR_ANY.
 */

#include "dns_server.h"
#include "dns_reply.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "lwip/sockets.h"

static const char *TAG = "dns_server";

#define DNS_PORT    53
#define DNS_MAX_LEN 512  /* Standard DNS UDP max */

static TaskHandle_t s_dns_task = NULL;

/* A reply is at most the question plus one answer. File-static: one task,
 * one reply at a time, and it keeps 528 bytes off the task's stack. */
static uint8_t s_rx_buffer[DNS_MAX_LEN];
static uint8_t s_tx_buffer[DNS_MAX_LEN + DNS_REPLY_ANSWER_LEN];

static void dns_server_task(void *pvParameters)
{
    (void)pvParameters;

    /* Bind to the AP address only, never INADDR_ANY: the station interface
     * must not answer DNS (the portal learned this when its captive server
     * spoofed the CDN host its own firmware download needed). */
    esp_netif_ip_info_t ap_ip;
    esp_netif_t *ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (!ap_netif || esp_netif_get_ip_info(ap_netif, &ap_ip) != ESP_OK) {
        ESP_LOGE(TAG, "Cannot get AP IP — DNS server not started");
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    struct sockaddr_in server_addr = {
        .sin_family = AF_INET,
        .sin_port = htons(DNS_PORT),
        .sin_addr.s_addr = ap_ip.ip.addr,
    };

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        ESP_LOGE(TAG, "Failed to create socket: errno %d", errno);
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }
    if (bind(sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        ESP_LOGE(TAG, "Failed to bind socket: errno %d", errno);
        close(sock);
        s_dns_task = NULL;
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "DNS server listening on " IPSTR ":%d", IP2STR(&ap_ip.ip), DNS_PORT);

    uint8_t ip[4];
    memcpy(ip, &ap_ip.ip.addr, sizeof(ip));   /* lwIP keeps it in network order */

    while (1) {
        struct sockaddr_in client_addr;
        socklen_t client_addr_len = sizeof(client_addr);
        int len = recvfrom(sock, s_rx_buffer, sizeof(s_rx_buffer), 0,
                           (struct sockaddr *)&client_addr, &client_addr_len);
        if (len < 0) {
            ESP_LOGW(TAG, "recvfrom failed: errno %d — server task exiting", errno);
            close(sock);
            s_dns_task = NULL;
            vTaskDelete(NULL);
            return;
        }

        dns_reply_info_t info;
        size_t reply_len = dns_reply_build(s_rx_buffer, (size_t)len, ip,
                                           s_tx_buffer, sizeof(s_tx_buffer), &info);
        if (reply_len == 0) {
            ESP_LOGD(TAG, "Dropped runt or truncated query (%d bytes)", len);
            continue;
        }
        sendto(sock, s_tx_buffer, reply_len, 0,
               (struct sockaddr *)&client_addr, client_addr_len);
        ESP_LOGD(TAG, "type=%u '%s' -> %s", info.qtype, info.qname,
                 info.kind == DNS_REPLY_A ? "A" : "NODATA");
    }
}

esp_err_t dns_server_start(void)
{
    if (s_dns_task != NULL) {
        return ESP_OK;
    }
    if (xTaskCreate(dns_server_task, "dns_server", 4096, NULL, 5, &s_dns_task) != pdPASS) {
        s_dns_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
