// SPDX-License-Identifier: GPL-3.0-only
/* Host mock of ESP-IDF's esp_image_format.h: only what api_flash_used.c uses. */
#ifndef ESP_IMAGE_FORMAT_H
#define ESP_IMAGE_FORMAT_H

#include <stdint.h>
#include "esp_err.h"

typedef enum {
    ESP_IMAGE_VERIFY = 0,
    ESP_IMAGE_VERIFY_SILENT = 1,
} esp_image_load_mode_t;

typedef struct {
    uint32_t offset;
    uint32_t size;
} esp_partition_pos_t;

typedef struct {
    uint32_t image_len;
} esp_image_metadata_t;

esp_err_t esp_image_verify(esp_image_load_mode_t mode,
                           const esp_partition_pos_t *part,
                           esp_image_metadata_t *data);

#endif /* ESP_IMAGE_FORMAT_H */
