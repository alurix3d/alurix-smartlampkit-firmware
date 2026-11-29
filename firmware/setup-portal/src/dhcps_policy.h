// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — DHCP server reply policy (BUG-327)
 *
 * The one decision the portal makes about a DHCP reply: whether to honour
 * the client's BOOTP broadcast flag. Pure, so it is host-tested
 * (firmware/tests/host/test_portal_dhcps.c); dhcps_unicast.c applies it
 * from inside lwIP's DHCP server hook.
 *
 * Why: the ESP32-C6 softAP does not buffer group-addressed frames for a
 * dozing station. Measured on bench 1 (BUG-327): a station in
 * WIFI_PS_MAX_MODEM received 4 of ~40 AP broadcasts, the same station awake
 * received 44 of 44. lwIP's dhcps honours the client's broadcast flag
 * (dhcpserver.c dhcps_response_ip_set), so a client that sets it has its
 * OFFER and ACK sent group-addressed — no 802.11 ACK, no retransmission, no
 * buffering — and every DHCP retry meets the same fate. Clearing the flag
 * routes the reply onto the unicast path, which IS buffered and released
 * against the beacon TIM: a dozing station completed DHCP 159/159 that way.
 *
 * This is a deliberate deviation from RFC 2131 §4.1, which offers the flag
 * to clients that cannot receive unicast IP datagrams before they have an
 * address. Every client this product meets can; the alternative on this
 * hardware is a reply that is simply dropped. CONFIG_SMARTLAMP_DHCP_FORCE_UNICAST
 * switches it off without a code change.
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** BOOTP flags word (network byte order) as lwIP stores it in the message. */
#define PORTAL_DHCPS_FLAG_BROADCAST_NET 0x0080u   /* 0x8000 big-endian, read on a little-endian core */

/** Minimum length of a BOOTP message: the fixed fields before options. */
#define PORTAL_DHCPS_MIN_MSG_LEN 240u

/**
 * The flags word the reply should carry, given the client's.
 *
 * @param client_flags_net  The request's flags, as stored (network order).
 * @param msg_len           Length of the message lwIP parsed.
 * @return 0 (unicast reply) for any well-formed request; the client's own
 *         word, untouched, for anything too short to be a BOOTP message —
 *         the hook must never turn a malformed request into a different one.
 */
uint16_t portal_dhcps_reply_flags(uint16_t client_flags_net, unsigned int msg_len);

#ifdef __cplusplus
}
#endif
