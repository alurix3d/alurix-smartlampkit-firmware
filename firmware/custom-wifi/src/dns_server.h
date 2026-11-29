// SPDX-License-Identifier: GPL-3.0-only
#ifndef DNS_SERVER_H
#define DNS_SERVER_H

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Start the captive DNS server on the softAP address, UDP port 53.
 *
 * Answers every A query with the AP's address and every other type with
 * NODATA, using the shared dns_reply builder. Call only once the AP netif
 * exists — wifi_manager_init() does so in the unprovisioned branch, and a
 * provisioned lamp never starts it (BUG-361). Idempotent.
 */
esp_err_t dns_server_start(void);

#ifdef __cplusplus
}
#endif

#endif // DNS_SERVER_H
