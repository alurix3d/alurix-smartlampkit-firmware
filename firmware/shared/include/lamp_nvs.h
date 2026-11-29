// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Shared NVS Key Definitions
 *
 * NVS namespace and key constants shared across all firmware images.
 * The setup portal writes these keys; runtime firmwares read them.
 *
 * IMPORTANT: Changing any of these strings will break cross-firmware
 * NVS compatibility. All firmwares MUST use these constants rather
 * than hardcoded strings.
 */

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* =========================================================================
 * NVS Schema Version (BUG-141 — docs/ota-architecture.md §7)
 * ========================================================================= */

/**
 * Current NVS schema version. Increment on ANY NVS key change, and add a
 * matching additive migration step in lamp_nvs_migrate.c (existing keys
 * never change type or meaning — see AGENTS.md §6 NVS Contract Rule).
 *
 * Schema v1 is defined as the key set at the moment the first beta board
 * ships (ota-architecture.md §7 note).
 *
 * Schema v2 (BUG-11, Phase 4): adds the custom-wifi update-client keys
 * NVS_KEY_UPD_LAST_CHECK, NVS_KEY_UPD_DISMISSED, NVS_KEY_UPD_SEEN_VER
 * and NVS_KEY_UPD_SEEN_SUM (additive; readers tolerate key-not-found,
 * so the migration step is a stamp-only no-op).
 *
 * Schema v3 (BUG-246): adds NVS_KEY_BOOT_POWER, the one power-on-behavior
 * encoding every firmware reads and writes. migrate_v2_to_v3 decodes the
 * pre-v3 NVS_KEY_POWER_ON_MODE byte once (with the zigbee decoder when
 * NVS_KEY_PROTOCOL says "zigbee", the custom-wifi decoder otherwise) and
 * writes the result under the new key. The old key is left as it was.
 */
#define NVS_SCHEMA_VERSION     3

/* =========================================================================
 * NVS Namespaces
 * ========================================================================= */

/** Wi-Fi credentials (written by setup portal, read by runtime firmwares) */
#define NVS_NS_WIFI_CREDS      "wifi_creds"

/** Device configuration (written by setup portal, read by runtime firmwares) */
#define NVS_NS_DEVICE_CONFIG   "dev_config"

/** Effects engine state (written/read by runtime firmwares) */
#define NVS_NS_FX_ENGINE       "fx_engine"

/** Thermal management (written/read by runtime firmwares) */
#define NVS_NS_THERMAL         "thermal"

/* =========================================================================
 * NVS Keys — Wi-Fi Credentials
 * ========================================================================= */

#define NVS_KEY_WIFI_SSID      "ssid"
#define NVS_KEY_WIFI_PASS      "pass"
#define NVS_KEY_WIFI_RSSI      "wifi_rssi"
#define NVS_KEY_STATIC_IP_EN   "static_ip_en"
#define NVS_KEY_STATIC_IP      "static_ip"
#define NVS_KEY_NETMASK        "netmask"
#define NVS_KEY_GATEWAY        "gateway"
#define NVS_KEY_DNS            "dns"

/* =========================================================================
 * NVS Keys — Device Configuration
 * ========================================================================= */

/** Selected protocol: "esphome", "custom-wifi", or "zigbee" */
#define NVS_KEY_PROTOCOL       "protocol"

/** User-assigned device name (up to 32 chars) */
#define NVS_KEY_DEVICE_NAME    "dev_name"

/** Enclosure material profile: "pla" or "high-temp" */
#define NVS_KEY_ENCLOSURE      "enclosure"

/** Warm white brightness boost level (uint8: 0=off, 1=low, 2=medium, 3=high) */
#define NVS_KEY_WW_BOOST       "ww_boost"

/**
 * Power-on behavior (uint8 lamp_boot_power_t: 0 restore, 1 always off,
 * 2 always on, 3 toggle) — the one encoding every firmware reads and
 * writes (BUG-246, schema v3). custom-wifi's /api/config power_on_mode
 * (0/1/2) and zigbee's ZCL StartUpOnOff (0x00/0x01/0x02/0xFF) are both
 * converted to and from this value at their own edge — see
 * lamp_boot_power.h. Absent = restore.
 */
#define NVS_KEY_BOOT_POWER     "boot_pwr"

/**
 * DEPRECATED (schema v3, BUG-246): the pre-v3 power-on byte. Its meaning
 * depends on who wrote it — custom-wifi stored 0=restore/1=off/2=on and
 * zigbee stored the raw ZCL StartUpOnOff byte under the same key, so the
 * two firmwares read each other's value wrongly. Read only by
 * migrate_v2_to_v3 (lamp_nvs_migrate.c), never written again. Kept so the
 * migration can decode it; do not add new readers.
 */
#define NVS_KEY_POWER_ON_MODE  "pwr_on"

/** Provisioning complete flag (uint8: 0=not provisioned, 1=provisioned) */
#define NVS_KEY_PROVISIONED    "provisioned"

/** Boot counter (uint32) */
#define NVS_KEY_BOOT_COUNT     "boot_count"

/** Stored NVS schema version (uint8) — written by lamp_nvs_migrate() */
#define NVS_KEY_SCHEMA_VER     "schema_ver"

/**
 * Consecutive boot-failure counter (uint8) — reserved for BUG-140's
 * 3-strike rollback counter. Defined here now so BUG-140 and BUG-141
 * share a single confirmed lamp_nvs.h change.
 */
#define NVS_KEY_BOOT_FAILS     "boot_fails"

/* =========================================================================
 * NVS Keys — Runtime Update Client (schema v2, BUG-11 — custom-wifi scope)
 * ========================================================================= */

/**
 * Epoch seconds of the last successful update-manifest check (int64).
 * Backs the once-per-day automatic check cap (ota-architecture.md §3.2,
 * D6.1) across reboots. Written only by custom-wifi; other firmwares
 * ignore it.
 */
#define NVS_KEY_UPD_LAST_CHECK "upd_last_chk"

/**
 * Dismissed update version (string, bare "X.Y.Z", ≤15 chars + NUL).
 * The update banner stays hidden for this and any older version; it
 * returns only for a strictly newer manifest version or a manual check
 * (D6.2). Written only by custom-wifi.
 */
#define NVS_KEY_UPD_DISMISSED  "upd_dismissed"

/**
 * Last SEEN update offer: version (string, bare "X.Y.Z") and its release
 * summary (string, ≤95 chars + NUL). Written on a successful check that
 * found an update, erased when a check finds none — so an undismissed
 * banner survives a reboot inside the daily-cap window (D6.2) instead of
 * vanishing for up to 24 h after a power blip. Banner state only: no
 * url/sha256 is persisted, so a restored offer can never drive an
 * install without a fresh check. Written only by custom-wifi.
 */
#define NVS_KEY_UPD_SEEN_VER   "upd_seen_ver"
#define NVS_KEY_UPD_SEEN_SUM   "upd_seen_sum"

/* =========================================================================
 * NVS Keys — Effects Engine State
 * ========================================================================= */

/** Serialised effects_state_t blob */
#define NVS_KEY_FX_STATE       "state"

/* =========================================================================
 * NVS Keys — Thermal Management
 * ========================================================================= */

/** Hardware temperature offset (int8, in tenths of °C) */
#define NVS_KEY_TEMP_OFFSET    "temp_offset"

/** Array of up to 20 thermal_event_t structures (blob) */
#define NVS_KEY_THERMAL_LOGS   "therm_logs"
#define NVS_KEY_CUSTOM_THRESH  "cust_thresh"
#define NVS_KEY_THERM_MODE     "therm_mode"

/* =========================================================================
 * NVS Keys — Provisioning State
 * ========================================================================= */

/**
 * First-connect flag (uint8: 1 = this is a fresh provisioning boot).
 * Set to 1 by the setup portal when credentials are saved.
 * Cleared to 0 by the runtime firmware after the first successful Wi-Fi
 * connection (or before rebooting back to the setup portal on failure).
 * This gate ensures the wipe animation and failure recovery only trigger
 * on the actual first connection, not on subsequent reboots.
 */
#define NVS_KEY_FIRST_CONNECT  "first_conn"

/**
 * Connection error flag (uint8: 1 = last provisioning attempt failed).
 * Written by the runtime firmware before rebooting back to factory on
 * credential failure. Read + cleared by the setup portal to display an
 * error banner to the user.
 */
#define NVS_KEY_CONN_ERROR     "conn_err"

/**
 * Download pending flag (uint8: 1 = download was in progress when
 * the device last lost power).  Written before starting a firmware
 * download.  Cleared on successful completion or user cancel.
 * Read on boot to decide whether to auto-resume the download.
 */
#define NVS_KEY_DL_PENDING     "dl_pend"

/**
 * Firmware key for a pending download (string, e.g. "custom-wifi").
 * Used together with NVS_KEY_DL_PENDING to auto-resume a download
 * that was interrupted by a power cycle.
 */
#define NVS_KEY_DL_FW_KEY      "dl_fw"

#ifdef __cplusplus
}
#endif
