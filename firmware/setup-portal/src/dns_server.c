// SPDX-License-Identifier: GPL-3.0-only
#include "dns_server.h"
#include "dns_reply.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "lwip/sockets.h"

static const char *TAG = "dns_server";

static void (*s_activity_cb)(void) = NULL;   /* BUG-320 */
static TaskHandle_t s_dns_task = NULL;
static int s_sock = -1;

void dns_server_set_activity_cb(void (*cb)(void)) {
    s_activity_cb = cb;
}
#define DNS_PORT 53
#define DNS_MAX_LEN 512  /* Standard DNS UDP max */

/* Reply buffer: a reply is at most the question plus one 16-byte answer, so
 * it can never exceed a max-size query plus the answer. File-static rather
 * than on the task's stack (one DNS task, one reply at a time). */
static uint8_t s_tx_buffer[DNS_MAX_LEN + DNS_REPLY_ANSWER_LEN];

static void dns_server_task(void *pvParameters) {
    struct sockaddr_in client_addr;
    socklen_t client_addr_len;
    uint8_t rx_buffer[DNS_MAX_LEN];

    while (1) {
        /* dns_server_start() made and bound the socket; s_sock owns it.
         * Re-read each time: stop takes it and closes it to wake us. */
        int sock = __atomic_load_n(&s_sock, __ATOMIC_SEQ_CST);
        client_addr_len = sizeof(client_addr);
        int len = sock < 0 ? -1 :
            recvfrom(sock, rx_buffer, sizeof(rx_buffer), 0, (struct sockaddr *)&client_addr, &client_addr_len);
        if (len < 0) {
            /* Socket closed under us (dns_server_stop, or the AP interface
             * went away): exit cleanly so a later dns_server_start() can
             * create a fresh task instead of finding a stale handle. */
            ESP_LOGI(TAG, "DNS socket closed — server task exiting");
            int fd = __atomic_exchange_n(&s_sock, -1, __ATOMIC_SEQ_CST);
            if (fd >= 0) {
                close(fd);
            }
            s_dns_task = NULL;
            vTaskDelete(NULL);
            return;
        }
        if (s_activity_cb) {
            s_activity_cb();   /* BUG-320: a query is AP activity */
        }
        /* Log client IP */
        char client_ip[16];
        inet_ntoa_r(client_addr.sin_addr, client_ip, sizeof(client_ip));

        /* BUG-321: the reply is built as header + question + answer by the
         * pure builder (dns_reply.c, host-tested under BUG-323), never by
         * appending to the received datagram — an EDNS0 OPT record in the
         * query used to end up between the question and the answer, and
         * the client parsed the OPT as the one answer. The log line below
         * reports what was actually built, not what was intended. */
        esp_netif_ip_info_t ip_info;
        esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
        if (!netif || esp_netif_get_ip_info(netif, &ip_info) != ESP_OK) {
            continue;
        }
        uint8_t ip[4];
        memcpy(ip, &ip_info.ip.addr, sizeof(ip));   /* lwIP keeps it in network order */

        dns_reply_info_t info;
        size_t reply_len = dns_reply_build(rx_buffer, (size_t)len, ip,
                                           s_tx_buffer, sizeof(s_tx_buffer), &info);

        ESP_LOGI(TAG, "[DNS] %s query type=%u for '%s' (%d bytes)",
                 client_ip, info.qtype, info.qname, len);

        if (reply_len == 0) {
            ESP_LOGW(TAG, "[DNS] -> dropped (runt or truncated question)");
            continue;
        }
        sendto(sock, s_tx_buffer, reply_len, 0, (struct sockaddr *)&client_addr, client_addr_len);
        if (info.kind == DNS_REPLY_A) {
            ESP_LOGI(TAG, "[DNS] -> A record: " IPSTR " (%u bytes)", IP2STR(&ip_info.ip),
                     (unsigned)reply_len);
        } else {
            ESP_LOGI(TAG, "[DNS] -> NODATA (non-A type %u)", info.qtype);
        }
    }
}

/* SP-10: the socket is made and bound here, before the task exists, so
 * s_sock owns the descriptor from the start. When the task made it, a
 * dns_server_stop() between its socket() and the hand-over found nothing to
 * close, then deleted the task holding a bound fd, and the next bind failed.
 * A failure is logged and the portal runs without captive DNS, as before
 * (app_main ESP_ERROR_CHECKs this, so it still answers ESP_OK). */
esp_err_t dns_server_start(void) {
    if (s_dns_task != NULL) {
        return ESP_OK;
    }
    /* Bind to AP interface IP only — NOT INADDR_ANY.
     * When bound to all interfaces, the captive portal DNS intercepts
     * STA-side DNS queries and spoofs CDN hostnames (e.g., R2 bucket)
     * with the AP IP, breaking HTTPS firmware downloads. */
    esp_netif_ip_info_t ap_ip;
    esp_netif_t *ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (!ap_netif || esp_netif_get_ip_info(ap_netif, &ap_ip) != ESP_OK) {
        ESP_LOGE(TAG, "Cannot get AP IP — DNS server not started");
        return ESP_OK;
    }

    struct sockaddr_in server_addr = {0};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(DNS_PORT);
    server_addr.sin_addr.s_addr = ap_ip.ip.addr;  /* AP IP only */

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        ESP_LOGE(TAG, "Failed to create socket: %d", errno);
        return ESP_OK;
    }
    if (bind(sock, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        ESP_LOGE(TAG, "Failed to bind socket: %d", errno);
        close(sock);
        return ESP_OK;
    }
    __atomic_store_n(&s_sock, sock, __ATOMIC_SEQ_CST);

    if (xTaskCreate(dns_server_task, "dns_server", 4096, NULL, 5, &s_dns_task) != pdPASS) {
        s_dns_task = NULL;
        sock = __atomic_exchange_n(&s_sock, -1, __ATOMIC_SEQ_CST);
        if (sock >= 0) {
            close(sock);
        }
        return ESP_OK;
    }
    ESP_LOGI(TAG, "DNS server listening on " IPSTR ":%d", IP2STR(&ap_ip.ip), DNS_PORT);
    return ESP_OK;
}

void dns_server_stop(void) {
    if (s_dns_task == NULL) {
        return;
    }
    /* Close the socket first so a task blocked in recvfrom() returns -1 and
     * exits on its own; __atomic_exchange_n ensures only one side closes the fd. */
    int sock = __atomic_exchange_n(&s_sock, -1, __ATOMIC_SEQ_CST);
    if (sock >= 0) {
        shutdown(sock, SHUT_RDWR);
        close(sock);
    }
    for (int i = 0; i < 10 && s_dns_task != NULL; i++) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    if (s_dns_task != NULL) {
        vTaskDelete(s_dns_task);
        s_dns_task = NULL;
    }
    ESP_LOGI(TAG, "DNS server stopped");
}
