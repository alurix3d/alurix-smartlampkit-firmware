// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — DHCP server reply policy (BUG-327). See the header.
 */

#include "dhcps_policy.h"

uint16_t portal_dhcps_reply_flags(uint16_t client_flags_net, unsigned int msg_len)
{
    if (msg_len < PORTAL_DHCPS_MIN_MSG_LEN) {
        return client_flags_net;
    }
    /* Clears the broadcast bit and the must-be-zero bits alike: the reply
     * is unicast to chaddr, which dhcps delivers through the static ARP
     * entry it keeps for the lease (CONFIG_LWIP_DHCPS_STATIC_ENTRIES). */
    return 0;
}
