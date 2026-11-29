// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — unicast DHCP replies (BUG-327)
 *
 * The lwIP-side half of dhcps_policy.h: called from the DHCP server's
 * post-parse hook (dhcps_hooks.h) in the lwIP task context, so no logging,
 * no allocation, no blocking. Compiled always; only reachable when
 * CONFIG_SMARTLAMP_DHCP_FORCE_UNICAST injects the hook.
 */

#include "dhcps_policy.h"
#include "sdkconfig.h"

#if CONFIG_SMARTLAMP_DHCP_FORCE_UNICAST

#include <stddef.h>
#include "dhcpserver/dhcpserver.h"

short portal_dhcps_post_state(void *msg, unsigned int len, short state)
{
    struct dhcps_msg *m = (struct dhcps_msg *)msg;
    if (m != NULL) {
        m->flags = portal_dhcps_reply_flags(m->flags, len);
    }
    return state;   /* never the server's decision, only the reply's delivery */
}

#endif /* CONFIG_SMARTLAMP_DHCP_FORCE_UNICAST */
