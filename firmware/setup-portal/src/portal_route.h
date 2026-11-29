// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal: serve or captive-redirect `GET /` (BUG-377)
 *
 * One httpd serves both netifs. On the AP side the portal is a captive
 * portal: a request whose Host is not the AP's own address is an OS
 * connectivity probe and gets a 303 to the portal. On the station side there
 * is nothing to capture — whoever reached the lamp's LAN address asked for the
 * lamp — so the page is always served.
 *
 * The decision used to be made from the Host string alone, with an allowlist
 * that happened to contain the lab LAN's prefix. It worked on the benches and
 * redirected every customer LAN to an address they could not reach.
 *
 * Pure function, no ESP-IDF: host-tested in
 * firmware/tests/host/test_portal_route.c. main.c supplies the interface.
 */

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** The softAP's own address, and the one hostname served alongside it (SP-062).
 *  Any other Host on the AP side is a captive probe. */
#define PORTAL_AP_HOST     "192.168.4.1"
#define PORTAL_AP_HOSTNAME "alurix.local"

typedef enum {
    PORTAL_ROOT_SERVE = 0,   /**< send the setup page */
    PORTAL_ROOT_REDIRECT,    /**< 303 to http://PORTAL_AP_HOST/ */
} portal_root_action_t;

/**
 * @param arrived_on_ap  the request's socket is bound to the AP netif address
 * @param host           the Host header value, or NULL when absent
 */
portal_root_action_t portal_root_decide(bool arrived_on_ap, const char *host);

#ifdef __cplusplus
}
#endif
