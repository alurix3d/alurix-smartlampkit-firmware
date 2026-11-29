// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Remote Syslog Client (BUG-25)
 *
 * Forwards all ESP_LOGx output to a remote UDP syslog server.
 * Compile-time only: enabled via CONFIG_SMARTLAMP_ENABLE_SYSLOG=y.
 *
 * Protocol: BSD syslog over UDP, RFC 5424 framing.
 *   Format: "<PRI>1 - <hostname> - - - - [<tag>] <message>\n"
 *   Facility: local0 (16). Severity mapped from ESP log level.
 *   Hostname: derived from MAC address (alurix-XXYYZZ).
 */

#include "sdkconfig.h"

#if CONFIG_SMARTLAMP_ENABLE_SYSLOG

#include "syslog_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#ifndef HOST_SYSLOG_TEST
#include "lwip/sockets.h"
#endif
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

#define SYSLOG_MAX_MSG  1024
#define SYSLOG_FACILITY 16   /* local0 */

static const char *TAG = "syslog";
static int   s_sock     = -1;
static vprintf_like_t s_orig_vprintf = NULL;

/* CW-15: keep the 2.1 KB formatting buffers and cached destination/hostname in
 * static storage guarded by a non-blocking flag so 2,048-byte tasks
 * (wifi_reconnect, upd_reboot) never overflow their stacks on ESP_LOGx.
 *
 * A line logged while another task holds the buffers (or from inside the
 * hook's own sendto) is not sent: it still reaches the UART, but syslog loses
 * it. Waiting instead could deadlock or invert priorities inside the log
 * call. s_dropped counts those lines and the next line that gets through
 * reports the count, so a gap in the remote log is never silent. */
static char               s_hostname[24] = "alurix-000000";
static struct sockaddr_in s_dest;
static char               s_raw[SYSLOG_MAX_MSG];
static char               s_pkt[SYSLOG_MAX_MSG + 64];
static atomic_flag        s_busy = ATOMIC_FLAG_INIT;
static atomic_uint        s_dropped = 0;

/* Map ESP log level character to RFC 5424 severity */
static int esp_level_to_severity(char level_char)
{
    switch (level_char) {
        case 'E': return 3; /* error       */
        case 'W': return 4; /* warning      */
        case 'I': return 6; /* informational */
        case 'D': return 7; /* debug        */
        case 'V': return 7; /* debug        */
        default:  return 6;
    }
}

/**
 * syslog_format_message — testable formatting helper.
 *
 * Formats a syslog packet into `out` (max `out_len` bytes).
 * Returns the number of bytes written (excluding NUL), or -1 on error.
 *
 * @param out       Output buffer
 * @param out_len   Size of output buffer
 * @param hostname  Device hostname string
 * @param severity  RFC 5424 severity (0-7)
 * @param msg       Log message string
 */
int syslog_format_message(char *out, size_t out_len,
                          const char *hostname, int severity,
                          const char *msg)
{
    int pri = (SYSLOG_FACILITY << 3) | (severity & 0x07);
    return snprintf(out, out_len, "<%d>1 - %s - - - - %s", pri, hostname, msg);
}

/* Frame s_raw as a syslog packet and send it. Call with s_busy held. */
static void send_raw(int severity)
{
    int pkt_len = syslog_format_message(s_pkt, sizeof(s_pkt), s_hostname, severity, s_raw);
    if (pkt_len <= 0) {
        return;
    }
    if ((size_t)pkt_len >= sizeof(s_pkt)) {
        pkt_len = (int)(sizeof(s_pkt) - 1);
    }
    /* Fire-and-forget UDP send — never block */
    lwip_sendto(s_sock, s_pkt, (size_t)pkt_len, 0,
                (struct sockaddr *)&s_dest, sizeof(s_dest));
}

/* The vprintf hook: called for every ESP_LOGx invocation. */
static int syslog_vprintf_hook(const char *fmt, va_list args)
{
    /* Copy before the original handler consumes args: a va_list passed to a
     * function that reads it is indeterminate afterwards (C11 7.16). */
    va_list args_copy;
    va_copy(args_copy, args);

    /* Forward to original handler first (preserves UART output) */
    int ret = s_orig_vprintf(fmt, args);

    if (s_sock < 0) {
        va_end(args_copy);
        return ret;
    }

    /* Non-blocking guard over the shared static buffers (CW-15). */
    if (atomic_flag_test_and_set(&s_busy)) {
        atomic_fetch_add(&s_dropped, 1);
        va_end(args_copy);
        return ret;
    }

    unsigned dropped = atomic_exchange(&s_dropped, 0);
    if (dropped > 0) {
        snprintf(s_raw, sizeof(s_raw),
                 "W syslog: %u line(s) not forwarded while another task was logging\n",
                 dropped);
        send_raw(esp_level_to_severity('W'));
    }

    /* Format the raw log message into static storage */
    vsnprintf(s_raw, sizeof(s_raw), fmt, args_copy);
    va_end(args_copy);

    /* Determine severity from first char of ESP log output (E/W/I/D/V) */
    send_raw(esp_level_to_severity(s_raw[0]));

    atomic_flag_clear(&s_busy);
    return ret;
}

esp_err_t syslog_client_init(void)
{
    uint8_t mac[6] = {0};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
        snprintf(s_hostname, sizeof(s_hostname), "alurix-%02X%02X%02X",
                 mac[3], mac[4], mac[5]);
    }

    memset(&s_dest, 0, sizeof(s_dest));
    s_dest.sin_family = AF_INET;
    s_dest.sin_port   = htons(CONFIG_SMARTLAMP_SYSLOG_PORT);
    inet_aton(CONFIG_SMARTLAMP_SYSLOG_HOST, &s_dest.sin_addr);

    s_sock = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_sock < 0) {
        ESP_LOGW(TAG, "Failed to create UDP socket for syslog");
        return ESP_FAIL;
    }

    /* Make socket non-blocking so a slow/absent syslog server never stalls logging */
    int flags = lwip_fcntl(s_sock, F_GETFL, 0);
    lwip_fcntl(s_sock, F_SETFL, flags | O_NONBLOCK);

    s_orig_vprintf = esp_log_set_vprintf(syslog_vprintf_hook);
    ESP_LOGI(TAG, "Syslog enabled → %s:%d",
             CONFIG_SMARTLAMP_SYSLOG_HOST, CONFIG_SMARTLAMP_SYSLOG_PORT);
    return ESP_OK;
}

#endif /* CONFIG_SMARTLAMP_ENABLE_SYSLOG */
