// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Default Device Name
 *
 * See lamp_device_name.h. Host-tested in firmware/tests/host/test_device_name.c.
 */

#include "lamp_device_name.h"

#include <stdio.h>

void lamp_format_default_device_name(char *buf, size_t len, const uint8_t mac[6])
{
    if (buf == NULL || len == 0) {
        return;
    }
    snprintf(buf, len, "Alurix Smart Lamp Kit %02X%02X", mac[4], mac[5]);
}
