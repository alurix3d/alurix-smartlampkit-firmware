// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — DHCP reply policy tests (BUG-327)
 *
 * Compiles the REAL firmware/setup-portal/src/dhcps_policy.c. The policy is
 * three lines; what the tests pin is the contract the hook relies on — a
 * well-formed request always gets a unicast reply, a malformed one is never
 * rewritten — and the network-order constant the broadcast bit reads as on
 * the little-endian core, which is the value the diagnostic branch observed
 * from the Mango bridge (`bcast=1 flags=0080`).
 */
#include "unity.h"
#include "dhcps_policy.h"

void setUp(void) {}
void tearDown(void) {}

static void test_broadcast_flag_is_cleared_for_a_bootp_message(void)
{
    /* The Mango's udhcpc sets the flag: flags word 0x8000 on the wire,
     * 0x0080 as lwIP stores it. */
    TEST_ASSERT_EQUAL_HEX16(0x0000,
        portal_dhcps_reply_flags(PORTAL_DHCPS_FLAG_BROADCAST_NET, 300));
    TEST_ASSERT_EQUAL_HEX16(0x0000,
        portal_dhcps_reply_flags(PORTAL_DHCPS_FLAG_BROADCAST_NET, PORTAL_DHCPS_MIN_MSG_LEN));
}

static void test_a_unicast_request_stays_unicast(void)
{
    /* The iPhone under BUG-324 cleared the flag; nothing changes for it. */
    TEST_ASSERT_EQUAL_HEX16(0x0000, portal_dhcps_reply_flags(0x0000, 300));
}

static void test_must_be_zero_bits_are_cleared_too(void)
{
    /* RFC 2131 §2: the other 15 bits MUST be zero; a client that set them
     * anyway gets a clean word back rather than an echo. */
    TEST_ASSERT_EQUAL_HEX16(0x0000, portal_dhcps_reply_flags(0xFFFF, 300));
    TEST_ASSERT_EQUAL_HEX16(0x0000, portal_dhcps_reply_flags(0x1234, 300));
}

static void test_a_runt_message_is_left_untouched(void)
{
    /* Anything shorter than the fixed BOOTP fields is not a message this
     * policy understands; the hook must not turn it into a different one. */
    TEST_ASSERT_EQUAL_HEX16(PORTAL_DHCPS_FLAG_BROADCAST_NET,
        portal_dhcps_reply_flags(PORTAL_DHCPS_FLAG_BROADCAST_NET, PORTAL_DHCPS_MIN_MSG_LEN - 1));
    TEST_ASSERT_EQUAL_HEX16(0x1234, portal_dhcps_reply_flags(0x1234, 0));
}

static void test_broadcast_constant_is_0x8000_in_network_order(void)
{
    /* Guard the constant against a well-meant "fix" to 0x8000: the field is
     * read as a host-order uint16 of two network-order bytes 80 00. */
    unsigned char wire[2] = { 0x80, 0x00 };
    uint16_t as_stored = (uint16_t)(wire[0] | (wire[1] << 8));   /* little-endian core */
    TEST_ASSERT_EQUAL_HEX16(PORTAL_DHCPS_FLAG_BROADCAST_NET, as_stored);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_broadcast_flag_is_cleared_for_a_bootp_message);
    RUN_TEST(test_a_unicast_request_stays_unicast);
    RUN_TEST(test_must_be_zero_bits_are_cleared_too);
    RUN_TEST(test_a_runt_message_is_left_untouched);
    RUN_TEST(test_broadcast_constant_is_0x8000_in_network_order);
    return UNITY_END();
}
