// SPDX-License-Identifier: GPL-3.0-only
/*
 * Alurix Smart Lamp Kit — lwIP hook injection for the DHCP server (BUG-327)
 *
 * This header is included into EVERY lwIP translation unit through
 * lwip_default_hooks.h (`#include ESP_IDF_LWIP_HOOK_FILENAME`); the define
 * is applied to the lwip component alone from ../CMakeLists.txt, only when
 * CONFIG_SMARTLAMP_DHCP_FORCE_UNICAST is set. Primitive types only — an
 * application header here breaks lwIP's own build in tedious ways.
 *
 * dhcpserver.c uses the hook as an expression whose value replaces `state`:
 *     state = LWIP_HOOK_DHCPS_POST_STATE(pmsg_dhcps, malloc_len, state);
 * It runs on the same message pointer that send_offer()/send_ack() read
 * immediately afterwards, which is what lets the flag be cleared without
 * patching any ESP-IDF source. The implementation returns `state`
 * unchanged — this hook changes delivery, never the server's decision.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Implemented in dhcps_unicast.c (main component). */
short portal_dhcps_post_state(void *msg, unsigned int len, short state);

#define LWIP_HOOK_DHCPS_POST_STATE(msg, len, state) \
    portal_dhcps_post_state((void *)(msg), (unsigned int)(len), (short)(state))

#ifdef __cplusplus
}
#endif
