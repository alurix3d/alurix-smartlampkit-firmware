// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Update Client Policy (BUG-11 / BUG-31)
 *
 * Pure decision logic — see fw_update_policy.h for the contract and
 * firmware/tests/host/test_fw_update_policy.c for the pinned behavior.
 */

#include <ctype.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "fw_update_policy.h"
#include "lamp_version_compare.h"

bool fw_update_cap_allows(int64_t now, int64_t last_check)
{
    if (last_check <= 0) return true;               /* never checked */
    if (now < last_check) return false;             /* clock behind anchor */
    return (now - last_check) >= FW_UPDATE_CHECK_CAP_SEC;
}

bool fw_update_auto_check_allowed(int64_t now, int64_t last_check,
                                  bool restored_offer_pending)
{
    if (restored_offer_pending) return true;
    return fw_update_cap_allows(now, last_check);
}

bool fw_update_install_allowed(bool check_ok,
                               bool update_available,
                               bool reboot_pending,
                               bool download_in_progress)
{
    /* Order matters only for readability — every one of these is a hard
     * refusal:
     *  - !check_ok: a boot-restored banner offer has no url/sha256; only
     *    a fresh successful check may install (the UI forces a check
     *    first in that state).
     *  - !update_available: the D1.2 compare gate — also the
     *    no-downgrade path (D6.6).
     *  - reboot_pending: a verified image already sits in the other slot
     *    with otadata pointed at it; starting another install in the
     *    pre-reboot window would erase that very slot.
     *  - download_in_progress: the engine is single-transfer. */
    return check_ok && update_available &&
           !reboot_pending && !download_in_progress;
}

int64_t fw_update_parse_build_date(const char *build_date)
{
    /* __DATE__: "Mmm dd yyyy" (day space-padded: "Aug  5 2026"). */
    if (build_date == NULL || strlen(build_date) < 11) return -1;

    static const char *months[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                     "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    int mon = -1;
    for (int i = 0; i < 12; i++) {
        if (strncmp(build_date, months[i], 3) == 0) { mon = i + 1; break; }
    }
    if (mon < 0) return -1;

    const char *p = build_date + 3;
    while (*p == ' ') p++;
    if (!isdigit((unsigned char)*p)) return -1;
    char *end = NULL;
    long day = strtol(p, &end, 10);
    if (end == p || *end != ' ' || day < 1 || day > 31) return -1;
    p = end + 1;
    if (!isdigit((unsigned char)*p)) return -1;
    long year = strtol(p, &end, 10);
    if (end == p || *end != '\0' || year < 1970 || year > 9999) return -1;

    /* Days from 1970-01-01 (Howard Hinnant's civil-days algorithm —
     * small enough to keep this module free of ESP/manifest includes). */
    int y = (int)year - (mon <= 2);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int yoe = (int)(y - era * 400);
    int doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 + (int)day - 1;
    int64_t doe = (int64_t)yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;
    return days * 86400LL;
}

int64_t fw_update_clamp_server_time(int64_t server_time, int64_t build_epoch)
{
    if (server_time <= 0) return 0;
    if (build_epoch > 0) {
        /* The binary provably existed before any response to it. */
        if (server_time < build_epoch) return 0;
        if (server_time > build_epoch + FW_UPDATE_MAX_DATE_AHEAD_SEC) return 0;
    }
    return server_time;
}

bool fw_update_install_url_allowed(const char *url, bool allow_http)
{
    if (url == NULL) return false;
    if (strncmp(url, "https://", 8) == 0 && url[8] != '\0') return true;
    if (allow_http &&
        strncmp(url, "http://", 7) == 0 && url[7] != '\0') return true;
    return false;
}

bool fw_update_banner_visible(const char *manifest_ver,
                              const char *current_ver,
                              const char *dismissed_ver)
{
    /* Strictly newer than the running firmware, or no banner at all
     * (D1.2 — fails closed on unparseable input). */
    if (!lamp_version_is_newer(manifest_ver, current_ver)) {
        return false;
    }

    /* Dismissal hides that version persistently; the banner returns only
     * for a strictly newer version (D6.2). An absent or unparseable
     * dismissed version hides nothing. */
    lamp_semver_t dismissed;
    if (dismissed_ver != NULL && lamp_version_parse(dismissed_ver, &dismissed)) {
        if (!lamp_version_is_newer(manifest_ver, dismissed_ver)) {
            return false;
        }
    }

    return true;
}
