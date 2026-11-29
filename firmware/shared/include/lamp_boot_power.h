// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Boot power policy (REQ §9.1 Power-On Behavior)
 *
 * Decides what on/off state the lamp shows on the FIRST frame after boot.
 * Pure functions, no I/O — host-tested in firmware/tests/host/test_boot_power.c.
 *
 * BUG-245: every firmware used to restore the saved state, start rendering,
 * and only then apply "Always Off" — so the lamp always flashed on for at
 * least one frame. The rule is now: resolve the boot power state BEFORE any
 * pixel is pushed. The effects engine applies this inside
 * effects_engine_init() via effects_engine_config_t.boot_power; ESPHome maps
 * the same policy onto the light component's restore mode before its setup.
 *
 * Storage (BUG-246, NVS schema v3): every firmware persists the policy as
 * the lamp_boot_power_t value itself under NVS_KEY_BOOT_POWER — the
 * canonical encoding (0 restore, 1 off, 2 on, 3 toggle). Each firmware's
 * external interface has its own value space and converts at the edge:
 *   - custom-wifi /api/config power_on_mode: 0=restore, 1=always off,
 *     2=always on (lamp_boot_power_from_nvs_mode / _to_nvs_mode)
 *   - zigbee ZCL StartUpOnOff: 0x00=off, 0x01=on, 0x02=toggle, 0xFF=restore
 *     (lamp_boot_power_from_zcl_startup / _to_zcl_startup)
 *   - esphome "Power On Behavior" select index: 0=Always Off, 1=Always On,
 *     2=Restore Last State (lamp_boot_power_from_esphome_select /
 *     _to_esphome_select) — the option order Home Assistant shows, which
 *     is not the canonical order
 * Before v3 the two firmwares wrote their own value space under the same
 * key, NVS_KEY_POWER_ON_MODE, and read each other's bytes wrongly. The two
 * legacy decoders also serve migrate_v2_to_v3, which decodes that byte once.
 * The functions below are the ONLY places any of these numbers are
 * interpreted.
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LAMP_BOOT_POWER_RESTORE = 0, /**< Come up in the last saved on/off state (default, zero-init) */
    LAMP_BOOT_POWER_OFF,         /**< Always start dark                                            */
    LAMP_BOOT_POWER_ON,          /**< Always start lit (last saved colour/brightness)              */
    LAMP_BOOT_POWER_TOGGLE,      /**< Flip the last saved on/off state (Zigbee StartUpOnOff 0x02)  */
} lamp_boot_power_t;

/**
 * Resolve the on/off state the lamp must show on its first frame.
 *
 * @param mode        The configured power-on behavior.
 * @param restored_on The on/off state loaded from persistent storage.
 * @return            true if the first frame must be lit, false if dark.
 */
bool lamp_boot_power_resolve(lamp_boot_power_t mode, bool restored_on);

/**
 * Decode the canonical NVS_KEY_BOOT_POWER byte (the lamp_boot_power_t value
 * itself: 0 restore, 1 off, 2 on, 3 toggle). Anything else — including an
 * unset key read back as 0, or a corrupt byte — is RESTORE.
 */
lamp_boot_power_t lamp_boot_power_from_canonical(uint8_t v);

/**
 * Decode custom-wifi's /api/config power_on_mode value (0=restore, 1=off,
 * 2=on). This is also the value space the pre-v3 NVS_KEY_POWER_ON_MODE
 * byte used when custom-wifi wrote it, which is why migrate_v2_to_v3 uses
 * this decoder for a non-zigbee device. Anything else is RESTORE.
 */
lamp_boot_power_t lamp_boot_power_from_nvs_mode(uint8_t v);

/**
 * Decode a ZCL StartUpOnOff value (0x00=off, 0x01=on, 0x02=toggle,
 * 0xFF=restore). Any other value (reserved range) is RESTORE. Zigbee's
 * attribute-write handler runs the written byte through this before
 * storing the canonical value; migrate_v2_to_v3 uses it for a device whose
 * pre-v3 byte was written by zigbee.
 */
lamp_boot_power_t lamp_boot_power_from_zcl_startup(uint8_t v);

/**
 * Encode a policy as a ZCL StartUpOnOff value (RESTORE=0xFF, OFF=0x00,
 * ON=0x01, TOGGLE=0x02) — what zigbee seeds and re-syncs the cluster
 * attribute with from the canonical stored value. Exact inverse of
 * lamp_boot_power_from_zcl_startup for all four policies.
 */
uint8_t lamp_boot_power_to_zcl_startup(lamp_boot_power_t mode);

/**
 * Encode a policy into custom-wifi's /api/config power_on_mode value space
 * (0=restore, 1=off, 2=on). TOGGLE has no custom-wifi spelling and maps to
 * RESTORE (0) — the same fail-safe the decoder applies to out-of-range
 * values.
 */
uint8_t lamp_boot_power_to_nvs_mode(lamp_boot_power_t mode);

/**
 * BUG-294: clamp a raw NVS_KEY_BOOT_POWER byte into custom-wifi's
 * /api/config contract (0/1/2). Identity for 0/1/2; 3 (toggle) and any
 * corrupt byte become 0 (restore). /api/config reports this, never the raw
 * byte. Equivalent to lamp_boot_power_to_nvs_mode(
 * lamp_boot_power_from_canonical(raw)).
 */
uint8_t lamp_boot_power_normalise_nvs_mode(uint8_t raw);

/**
 * EH-10: decode the ESPHome "Power On Behavior" select index (0=Always Off,
 * 1=Always On, 2=Restore Last State). Anything else is RESTORE.
 */
lamp_boot_power_t lamp_boot_power_from_esphome_select(int index);

/**
 * EH-10: encode a policy as the ESPHome select index (OFF=0, ON=1,
 * RESTORE=2). TOGGLE has no ESPHome option and shows as Restore Last State
 * (2) — custom-wifi's fail-safe. ESPHome writes NVS_KEY_BOOT_POWER only when
 * the user picks an option, so a toggle set over Zigbee survives a boot
 * into ESPHome until the user changes it there.
 */
int lamp_boot_power_to_esphome_select(lamp_boot_power_t mode);

/** Human-readable name for logs. */
const char *lamp_boot_power_name(lamp_boot_power_t mode);

#ifdef __cplusplus
}
#endif
