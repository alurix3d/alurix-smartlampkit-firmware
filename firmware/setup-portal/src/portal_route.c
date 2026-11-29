// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Setup portal `GET /` routing (BUG-377).
 * See portal_route.h. Pure; host-tested.
 */

#include "portal_route.h"

#include <string.h>

/* The whole Host value, alone or with a port — never a substring of it. */
static bool host_is(const char *host, const char *name)
{
    const size_t n = strlen(name);
    return strncmp(host, name, n) == 0 && (host[n] == '\0' || host[n] == ':');
}

portal_root_action_t portal_root_decide(bool arrived_on_ap, const char *host)
{
    if (!arrived_on_ap || host == NULL || host[0] == '\0') {
        return PORTAL_ROOT_SERVE;
    }
    if (host_is(host, PORTAL_AP_HOST) || host_is(host, PORTAL_AP_HOSTNAME)) {
        return PORTAL_ROOT_SERVE;
    }
    return PORTAL_ROOT_REDIRECT;
}
