// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "esp_err.h"
#include "esp_idf_shims.h"

esp_err_t nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *v);
esp_err_t nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v);
esp_err_t nvs_get_i8(nvs_handle_t h, const char *k, int8_t *v);
esp_err_t nvs_get_str(nvs_handle_t h, const char *k, char *v, size_t *l);
esp_err_t nvs_set_str(nvs_handle_t h, const char *k, const char *v);
esp_err_t nvs_erase_key(nvs_handle_t h, const char *k);
esp_err_t nvs_erase_all(nvs_handle_t h);

/* BUG-27: the boot counter is a u32. Declarations only — a test that
 * exercises them (test_boot_count.c) supplies the in-memory implementation. */
esp_err_t nvs_get_u32(nvs_handle_t h, const char *k, uint32_t *v);
esp_err_t nvs_set_u32(nvs_handle_t h, const char *k, uint32_t v);
