// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock esp_littlefs.h for host unit tests
 * Allows preset_manager.c to compile on host.
 */

#pragma once

#include "esp_err.h"
#include <stdbool.h>

typedef struct {
    const char *base_path;
    const char *partition_label;
    bool format_if_mount_failed;
    bool dont_mount;
} esp_vfs_littlefs_conf_t;

static inline bool esp_littlefs_mounted(const char *partition_label) {
    (void)partition_label;
    return false;
}

static inline esp_err_t esp_vfs_littlefs_register(const esp_vfs_littlefs_conf_t *conf) {
    (void)conf;
    return ESP_OK;
}

static inline esp_err_t esp_littlefs_info(const char *partition_label, size_t *total_bytes, size_t *used_bytes) {
    (void)partition_label;
    if (total_bytes) *total_bytes = 100000;
    if (used_bytes) *used_bytes = 50000;
    return ESP_OK;
}
