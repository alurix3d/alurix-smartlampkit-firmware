// SPDX-License-Identifier: GPL-3.0-only
#ifndef DNS_SERVER_H
#define DNS_SERVER_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the simple captive portal DNS server on UDP port 53.
 * It resolves all A record queries to the AP's IP address to trigger captive portal detection.
 */
esp_err_t dns_server_start(void);

void dns_server_stop(void);

/**
 * BUG-320: register a callback invoked on every DNS query received. The
 * portal uses it to count DNS traffic as AP activity — a phone that is
 * associated and resolving captive-portal probes is not idle, even when
 * no HTTP request has completed yet.
 */
void dns_server_set_activity_cb(void (*cb)(void));

#ifdef __cplusplus
}
#endif

#endif // DNS_SERVER_H
