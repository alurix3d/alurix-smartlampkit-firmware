// SPDX-License-Identifier: GPL-3.0-only
/**
 * ESP-IDF Shims for Host Unit Tests
 *
 * Minimal stubs that let shared library code compile on x86 without
 * pulling in the real ESP-IDF SDK.  Only the types and functions that
 * are actually referenced by the host-testable subset are defined.
 */

#pragma once

#include <stdint.h>
#include <stdio.h>

/* =========================================================================
 * ESP logging stubs
 * ========================================================================= */

#define ESP_LOGE(tag, fmt, ...) ((void)0)
#define ESP_LOGW(tag, fmt, ...) ((void)0)
#define ESP_LOGI(tag, fmt, ...) ((void)0)
#define ESP_LOGD(tag, fmt, ...) ((void)0)

/* =========================================================================
 * ESP error codes
 * ========================================================================= */

typedef int esp_err_t;
#define ESP_OK            0
#define ESP_FAIL         -1
#define ESP_ERR_NVS_NOT_FOUND  0x1102

/* =========================================================================
 * NVS stubs (for files that reference NVS but we don't test NVS on host)
 * ========================================================================= */

typedef uint32_t nvs_handle_t;

typedef enum {
    NVS_READONLY,
    NVS_READWRITE,
} nvs_open_mode_t;

#ifdef HOST_NVS_FULL_MOCK
/* The test provides a real (in-memory) NVS mock — see test_nvs_migrate.c.
 * Declarations only; the test target compiles with -DHOST_NVS_FULL_MOCK. */
esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h);
void nvs_close(nvs_handle_t h);
esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *l);
esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t l);
esp_err_t nvs_commit(nvs_handle_t h);
#else
static inline esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *h) {
    (void)ns; (void)mode; *h = 0; return ESP_ERR_NVS_NOT_FOUND;
}
static inline void nvs_close(nvs_handle_t h) { (void)h; }
static inline esp_err_t nvs_get_blob(nvs_handle_t h, const char *k, void *v, size_t *l) {
    (void)h; (void)k; (void)v; (void)l; return ESP_ERR_NVS_NOT_FOUND;
}
static inline esp_err_t nvs_set_blob(nvs_handle_t h, const char *k, const void *v, size_t l) {
    (void)h; (void)k; (void)v; (void)l; return ESP_OK;
}
static inline esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_OK; }
#endif /* HOST_NVS_FULL_MOCK */
