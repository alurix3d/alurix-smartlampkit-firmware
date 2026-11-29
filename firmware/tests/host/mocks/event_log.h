// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock event_log.h for host unit tests.
 *
 * Intentionally declaration-free by default: several tests (e.g.
 * test_ota_download.c, test_wifi_reconnect.c) define their own *static*
 * event_log_write() shim before #including the module under test, and an
 * extern declaration here would clash with those.
 *
 * A test that compiles a shared module as its own translation unit
 * (rather than via #include) defines HOST_EVENT_LOG_EXTERN on the target
 * and provides the implementation itself — see test_nvs_migrate.c.
 */

#pragma once

#ifdef HOST_EVENT_LOG_EXTERN
void event_log_write(const char *tag, const char *format, ...);
#endif
