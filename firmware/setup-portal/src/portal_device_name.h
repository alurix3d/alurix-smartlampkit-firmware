// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal: the stored device name (SP-05)
 */

#pragma once

#include "nvs.h"

/**
 * Store the device name a provisioning step leaves behind: requested_name
 * when one was sent, else keep the name NVS already holds, else write the
 * MAC-derived default (lamp_format_default_device_name). Writes to an open
 * NVS_NS_DEVICE_CONFIG handle; the caller commits.
 *
 * Host-tested in firmware/tests/host/test_portal_device_name.c.
 *
 * @param cfg_h           Open read-write handle on NVS_NS_DEVICE_CONFIG
 * @param requested_name  dev_name from the request; NULL or "" keeps the name
 */
void portal_ensure_device_name(nvs_handle_t cfg_h, const char *requested_name);
