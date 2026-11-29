// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot power policy (REQ §9.1)
 * See lamp_boot_power.h. Pure, host-testable.
 */

#include "lamp_boot_power.h"

bool lamp_boot_power_resolve(lamp_boot_power_t mode, bool restored_on)
{
    switch (mode) {
        case LAMP_BOOT_POWER_OFF:    return false;
        case LAMP_BOOT_POWER_ON:     return true;
        case LAMP_BOOT_POWER_TOGGLE: return !restored_on;
        case LAMP_BOOT_POWER_RESTORE:
        default:                     return restored_on;
    }
}

lamp_boot_power_t lamp_boot_power_from_canonical(uint8_t v)
{
    switch (v) {
        case LAMP_BOOT_POWER_OFF:    return LAMP_BOOT_POWER_OFF;
        case LAMP_BOOT_POWER_ON:     return LAMP_BOOT_POWER_ON;
        case LAMP_BOOT_POWER_TOGGLE: return LAMP_BOOT_POWER_TOGGLE;
        case LAMP_BOOT_POWER_RESTORE:
        default:                     return LAMP_BOOT_POWER_RESTORE;
    }
}

lamp_boot_power_t lamp_boot_power_from_nvs_mode(uint8_t v)
{
    switch (v) {
        case 1:  return LAMP_BOOT_POWER_OFF;
        case 2:  return LAMP_BOOT_POWER_ON;
        case 0:
        default: return LAMP_BOOT_POWER_RESTORE;
    }
}

lamp_boot_power_t lamp_boot_power_from_zcl_startup(uint8_t v)
{
    switch (v) {
        case 0x00: return LAMP_BOOT_POWER_OFF;
        case 0x01: return LAMP_BOOT_POWER_ON;
        case 0x02: return LAMP_BOOT_POWER_TOGGLE;
        case 0xFF:
        default:   return LAMP_BOOT_POWER_RESTORE;
    }
}

uint8_t lamp_boot_power_to_zcl_startup(lamp_boot_power_t mode)
{
    switch (mode) {
        case LAMP_BOOT_POWER_OFF:    return 0x00;
        case LAMP_BOOT_POWER_ON:     return 0x01;
        case LAMP_BOOT_POWER_TOGGLE: return 0x02;
        case LAMP_BOOT_POWER_RESTORE:
        default:                     return 0xFF;
    }
}

uint8_t lamp_boot_power_to_nvs_mode(lamp_boot_power_t mode)
{
    switch (mode) {
        case LAMP_BOOT_POWER_OFF: return 1;
        case LAMP_BOOT_POWER_ON:  return 2;
        case LAMP_BOOT_POWER_TOGGLE:
        case LAMP_BOOT_POWER_RESTORE:
        default:                  return 0;
    }
}

uint8_t lamp_boot_power_normalise_nvs_mode(uint8_t raw)
{
    return lamp_boot_power_to_nvs_mode(lamp_boot_power_from_canonical(raw));
}

lamp_boot_power_t lamp_boot_power_from_esphome_select(int index)
{
    switch (index) {
        case 0:  return LAMP_BOOT_POWER_OFF;
        case 1:  return LAMP_BOOT_POWER_ON;
        case 2:
        default: return LAMP_BOOT_POWER_RESTORE;
    }
}

int lamp_boot_power_to_esphome_select(lamp_boot_power_t mode)
{
    switch (mode) {
        case LAMP_BOOT_POWER_OFF: return 0;
        case LAMP_BOOT_POWER_ON:  return 1;
        case LAMP_BOOT_POWER_TOGGLE:
        case LAMP_BOOT_POWER_RESTORE:
        default:                  return 2;
    }
}

const char *lamp_boot_power_name(lamp_boot_power_t mode)
{
    switch (mode) {
        case LAMP_BOOT_POWER_OFF:     return "always off";
        case LAMP_BOOT_POWER_ON:      return "always on";
        case LAMP_BOOT_POWER_TOGGLE:  return "toggle";
        case LAMP_BOOT_POWER_RESTORE:
        default:                      return "restore";
    }
}
