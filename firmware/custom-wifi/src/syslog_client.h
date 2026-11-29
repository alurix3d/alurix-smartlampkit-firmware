// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Remote Syslog Client (BUG-25)
 *
 * Developer-only compile-time feature. Controlled by CONFIG_SMARTLAMP_ENABLE_SYSLOG.
 * When disabled (default), the init function is a no-op inline stub so call
 * sites require no #ifdef guards.
 *
 * Target host and port are set at compile time via Kconfig:
 *   CONFIG_SMARTLAMP_SYSLOG_HOST  — IPv4 address string
 *   CONFIG_SMARTLAMP_SYSLOG_PORT  — UDP port (default 514)
 *
 * No runtime configuration. No NVS usage. No web UI.
 */

#pragma once
#include "esp_err.h"

#if CONFIG_SMARTLAMP_ENABLE_SYSLOG

/**
 * Install the syslog vprintf hook.
 * Must be called after Wi-Fi has obtained an IP address.
 * After this call, all ESP_LOGx output is forwarded to the
 * configured syslog server via UDP in addition to normal UART output.
 *
 * @return ESP_OK on success, ESP_FAIL if socket creation fails.
 */
esp_err_t syslog_client_init(void);

#else

/** No-op stub — compiled out when syslog is disabled. */
static inline esp_err_t syslog_client_init(void) { return ESP_OK; }

#endif /* CONFIG_SMARTLAMP_ENABLE_SYSLOG */
