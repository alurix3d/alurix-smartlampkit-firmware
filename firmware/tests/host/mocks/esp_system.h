// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock esp_system.h for host unit tests.
 *
 * Mirrors ESP-IDF v5.x's esp_reset_reason_t so shared modules that classify a
 * reset can be compiled and tested on the host exactly as they ship
 * (test_reset_reason.c). Keep the enumerator ORDER identical to ESP-IDF's —
 * these are implicit ordinals, and a reordering here would let a host test
 * pass while the device mapped every reason to the wrong name.
 */

#pragma once

typedef enum {
    ESP_RST_UNKNOWN,    /**< Reset reason can not be determined */
    ESP_RST_POWERON,    /**< Reset due to power-on event */
    ESP_RST_EXT,        /**< Reset by external pin */
    ESP_RST_SW,         /**< Software reset via esp_restart */
    ESP_RST_PANIC,      /**< Software reset due to exception/panic */
    ESP_RST_INT_WDT,    /**< Reset due to interrupt watchdog */
    ESP_RST_TASK_WDT,   /**< Reset due to task watchdog */
    ESP_RST_WDT,        /**< Reset due to other watchdogs */
    ESP_RST_DEEPSLEEP,  /**< Reset after exiting deep sleep mode */
    ESP_RST_BROWNOUT,   /**< Brownout reset (software or hardware) */
    ESP_RST_SDIO,       /**< Reset over SDIO */
    ESP_RST_USB,        /**< Reset by USB peripheral */
    ESP_RST_JTAG,       /**< Reset by JTAG */
    ESP_RST_EFUSE,      /**< Reset due to efuse error */
    ESP_RST_PWR_GLITCH, /**< Reset due to power glitch detected */
    ESP_RST_CPU_LOCKUP, /**< Reset due to CPU lock up */
} esp_reset_reason_t;

esp_reset_reason_t esp_reset_reason(void);
