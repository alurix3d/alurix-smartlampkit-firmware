// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Update Client Policy (BUG-11 / BUG-31)
 *
 * The pure decision logic behind the custom-wifi OTA update client
 * (docs/ota-architecture.md §3.2, D6.1/D6.2): the once-per-day automatic
 * check cap and the banner-visibility state machine. No ESP-IDF
 * dependencies — host-tested in firmware/tests/host/test_fw_update_policy.c;
 * fw_update_check.c supplies the I/O around these decisions.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The automatic check cap: at most one automatic check per this many
 *  seconds (D6.1 "max once per day"). Manual checks bypass the cap. */
#define FW_UPDATE_CHECK_CAP_SEC (24 * 60 * 60)

/**
 * Decide whether an AUTOMATIC (web-UI-open) update check may run now.
 *
 * @param now         current epoch seconds (device clock; anchored to the
 *                    CDN's Date header by fw_update_check.c — see the
 *                    clock-bootstrap note there)
 * @param last_check  epoch seconds of the last successful check, ≤0 if never
 * @return true when the check is allowed:
 *         - never checked (last_check ≤ 0), or
 *         - a full FW_UPDATE_CHECK_CAP_SEC has elapsed.
 *         When now < last_check (clock went backwards / not yet anchored)
 *         the cap holds — the clock bootstrap restores now ≥ last_check on
 *         boot, so this conservative branch cannot wedge the client, and a
 *         manual check always remains available.
 */
bool fw_update_cap_allows(int64_t now, int64_t last_check);

/**
 * BUG-355: whether an AUTOMATIC check may run, including the one exemption
 * from the daily cap. A boot that restored a persisted offer (D6.2: version
 * and summary only, deliberately no url/sha256) cannot install until a fresh
 * check succeeds; before this, the cap blocked that check until the user
 * opened the page and clicked Install, which then hung on one forced
 * request. With @p restored_offer_pending the check runs at boot so the
 * offer is installable by the time the page opens. The caller clears the
 * flag once a check actually starts — one exemption per boot, never a
 * standing bypass.
 */
bool fw_update_auto_check_allowed(int64_t now, int64_t last_check,
                                  bool restored_offer_pending);

/**
 * The install entry gate (D6.3/D6.6). Install may start only when a
 * FRESH check succeeded (a boot-restored banner offer carries no
 * url/sha256 and cannot install), an update is actually available
 * (strictly-newer — the no-downgrade path), no verified image is
 * waiting for its reboot (window between on_verified_cb and restart:
 * a second install here would erase the slot otadata already points
 * at), and the download engine is idle.
 */
bool fw_update_install_allowed(bool check_ok,
                               bool update_available,
                               bool reboot_pending,
                               bool download_in_progress);

/**
 * Parse a compiler __DATE__ string ("Aug 25 2026") into epoch seconds
 * at UTC midnight. @return epoch, or -1 on parse failure.
 */
int64_t fw_update_parse_build_date(const char *build_date);

/** Longest plausible lead of a CDN Date over this binary's build date.
 *  15 years (CW-12) covers the full service life of a deployed lamp that
 *  runs a build for several years before checking, while still rejecting
 *  poisoned far-future Date headers that would wedge the forward-only clock. */
#define FW_UPDATE_MAX_DATE_AHEAD_SEC (15LL * 366 * 24 * 60 * 60)

/**
 * Sanity-clamp a server Date before it may touch the clock or the
 * persisted daily-cap stamp. A plausible time is newer than the build
 * date (the binary provably existed before any response to it) and no
 * more than FW_UPDATE_MAX_DATE_AHEAD_SEC past it — bounding both a
 * poisoned forward-only anchor and any 32-bit truncation artifact.
 *
 * @param server_time epoch secs from the Date header (0/-1 = absent)
 * @param build_epoch this binary's build date (≤0 disables the upper
 *                    bound check — never expected in practice)
 * @return server_time when plausible, else 0 (ignore)
 */
int64_t fw_update_clamp_server_time(int64_t server_time, int64_t build_epoch);

/**
 * Decide whether the "Update available" banner shows (D6.2).
 *
 * Visible only when the manifest version is strictly newer than the
 * running version (D1.2, fails closed on garbage) AND it is newer than
 * the persistently dismissed version. Dismissing "1.3.0" hides 1.3.0
 * (and anything older) until a strictly newer version appears; a NULL or
 * unparseable dismissed version hides nothing.
 */
bool fw_update_banner_visible(const char *manifest_ver,
                              const char *current_ver,
                              const char *dismissed_ver);

/**
 * BUG-143 / BUG-254: may an install proceed against this binary URL?
 *
 * Production policy is HTTPS-only — TLS via the embedded certificate
 * bundle; the engine itself happily speaks plain HTTP, so this gate is
 * where the policy lives. `allow_http` is true only in test-API builds
 * (CONFIG_SMARTLAMP_TEST_API), where the BUG-254 bench fixture serves
 * installs over plain HTTP on the bench LAN. check_shipped_config.py
 * rejects any shipped build with the test API enabled, so the
 * relaxation cannot reach a customer device.
 *
 * @return true for "https://…" always; "http://…" only when allow_http;
 *         false for NULL, empty, or any other scheme.
 */
bool fw_update_install_url_allowed(const char *url, bool allow_http);

#ifdef __cplusplus
}
#endif
