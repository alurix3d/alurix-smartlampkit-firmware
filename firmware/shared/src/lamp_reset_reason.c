// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Reset reason reporting (BUG-248)
 *
 * See lamp_reset_reason.h for why this exists at all.
 */

#include "lamp_reset_reason.h"
#include "event_log.h"

#include "esp_log.h"

static const char *TAG = "boot";

/* Indexed by esp_reset_reason_t. Order MUST track ESP-IDF's enum — the host
 * mock (firmware/tests/host/mocks/esp_system.h) mirrors it for exactly this
 * reason, and test_reset_reason.c pins the strings the HIL detector greps. */
static const char *const RESET_NAMES[] = {
    [ESP_RST_UNKNOWN]    = "UNKNOWN",
    [ESP_RST_POWERON]    = "POWERON",
    [ESP_RST_EXT]        = "EXT",
    [ESP_RST_SW]         = "SW",
    [ESP_RST_PANIC]      = "PANIC",
    [ESP_RST_INT_WDT]    = "INT_WDT",
    [ESP_RST_TASK_WDT]   = "TASK_WDT",
    [ESP_RST_WDT]        = "WDT",
    [ESP_RST_DEEPSLEEP]  = "DEEPSLEEP",
    [ESP_RST_BROWNOUT]   = "BROWNOUT",
    [ESP_RST_SDIO]       = "SDIO",
    [ESP_RST_USB]        = "USB",
    [ESP_RST_JTAG]       = "JTAG",
    [ESP_RST_EFUSE]      = "EFUSE",
    [ESP_RST_PWR_GLITCH] = "PWR_GLITCH",
    [ESP_RST_CPU_LOCKUP] = "CPU_LOCKUP",
};

#define RESET_NAME_COUNT (sizeof(RESET_NAMES) / sizeof(RESET_NAMES[0]))

const char *lamp_reset_reason_name(esp_reset_reason_t reason)
{
    if ((int)reason < 0 || (size_t)reason >= RESET_NAME_COUNT) {
        return "UNKNOWN";
    }
    const char *name = RESET_NAMES[reason];
    return name ? name : "UNKNOWN";
}

bool lamp_reset_is_fault(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_BROWNOUT:
    case ESP_RST_EFUSE:
    case ESP_RST_PWR_GLITCH:
    case ESP_RST_CPU_LOCKUP:
        return true;
    default:
        /* POWERON / SW / EXT / USB / JTAG / DEEPSLEEP / SDIO are things the
         * bench (or a user) does on purpose; UNKNOWN is suspicious but not
         * proof. See the header. */
        return false;
    }
}

void lamp_reset_reason_report(void)
{
    esp_reset_reason_t reason = esp_reset_reason();
    const char *name = lamp_reset_reason_name(reason);
    bool fault = lamp_reset_is_fault(reason);

    if (fault) {
        ESP_LOGE(TAG, "Reset reason: %s (FAULT)", name);
    } else {
        ESP_LOGI(TAG, "Reset reason: %s", name);
    }

    /* The recoverable half: readable with DUMP_LOG once the port is back,
     * which is what a capture lost to USB re-enumeration needs (BUG-248).
     * RAM-backed, so it covers this boot only. */
    event_log_write(TAG, "Reset reason: %s%s", name, fault ? " (FAULT)" : "");
}
