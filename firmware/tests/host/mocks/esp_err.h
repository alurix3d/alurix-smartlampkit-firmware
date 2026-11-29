// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock esp_err.h for host unit tests
 */
#pragma once

typedef int esp_err_t;

#define ESP_OK              0
#define ESP_FAIL           -1
#define ESP_ERR_NO_MEM              0x101
#define ESP_ERR_INVALID_ARG         0x102
#define ESP_ERR_INVALID_STATE       0x103
#define ESP_ERR_NVS_NOT_FOUND       0x1102
#define ESP_ERR_NOT_FOUND           0x105
#define ESP_ERR_INVALID_SIZE        0x10A
#define ESP_ERROR_CHECK(x)  ((void)(x))
#define ESP_ERR_INVALID_RESPONSE    0x108
#define ESP_ERR_NOT_SUPPORTED       0x106

/* Enough of esp_err_to_name() for host tests to compile code that names an
 * error in a real (non-macro) call. ESP_LOGx is a no-op macro here, so its
 * arguments are never evaluated and this went unneeded until preset_manager
 * started passing an error name to event_log_write() (BUG-236).
 *
 * Opt-IN: several suites (test_fw_manifest, test_ota_download) already
 * define their own, so defining this unconditionally would break them. */
#ifdef HOST_MOCK_ESP_ERR_TO_NAME
static inline const char *esp_err_to_name(esp_err_t code)
{
    switch (code) {
    case ESP_OK:                   return "ESP_OK";
    case ESP_FAIL:                 return "ESP_FAIL";
    case ESP_ERR_NO_MEM:           return "ESP_ERR_NO_MEM";
    case ESP_ERR_INVALID_ARG:      return "ESP_ERR_INVALID_ARG";
    case ESP_ERR_INVALID_STATE:    return "ESP_ERR_INVALID_STATE";
    case ESP_ERR_NOT_FOUND:        return "ESP_ERR_NOT_FOUND";
    case ESP_ERR_INVALID_SIZE:     return "ESP_ERR_INVALID_SIZE";
    case ESP_ERR_INVALID_RESPONSE: return "ESP_ERR_INVALID_RESPONSE";
    case ESP_ERR_NVS_NOT_FOUND:    return "ESP_ERR_NVS_NOT_FOUND";
    default:                       return "UNKNOWN";
    }
}
#endif /* HOST_MOCK_ESP_ERR_TO_NAME */
