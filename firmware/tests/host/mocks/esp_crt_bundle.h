// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock esp_crt_bundle.h for host unit tests (BUG-250).
 */

#pragma once

#include "esp_err.h"

static inline esp_err_t esp_crt_bundle_attach(void *conf)
{
    (void)conf;
    return ESP_OK;
}
