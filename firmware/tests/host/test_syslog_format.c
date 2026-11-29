// SPDX-License-Identifier: GPL-3.0-only
/**
 * test_syslog_format.c — Host unit tests for syslog formatting and client hook (BUG-25, CW-15)
 *
 * Compiles the REAL firmware/custom-wifi/src/syslog_client.c with mocked lwIP
 * socket and ESP-IDF MAC/log hooks to verify RFC 5424 formatting, cached
 * hostname/destination initialisation, and the non-blocking static-buffer
 * guard in syslog_vprintf_hook().
 */
#include "unity.h"
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CONFIG_SMARTLAMP_ENABLE_SYSLOG 1
#define CONFIG_SMARTLAMP_SYSLOG_HOST   "192.168.1.100"
#define CONFIG_SMARTLAMP_SYSLOG_PORT   514
#define HOST_SYSLOG_TEST               1

/* --- Minimal lwIP / ESP-IDF shims for syslog_client.c --- */
#define AF_INET      2
#define SOCK_DGRAM   2
#define IPPROTO_UDP  17
#define F_GETFL      3
#define F_SETFL      4
#define O_NONBLOCK   0x04

struct in_addr {
    uint32_t s_addr;
};

struct sockaddr {
    uint16_t sa_family;
    char     sa_data[14];
};

struct sockaddr_in {
    uint16_t       sin_family;
    uint16_t       sin_port;
    struct in_addr sin_addr;
};

typedef int (*vprintf_like_t)(const char *fmt, va_list args);

typedef enum {
    ESP_MAC_WIFI_STA = 0,
} esp_mac_type_t;

#include "esp_err.h"

static uint16_t htons(uint16_t v)
{
    return (uint16_t)((v >> 8) | (v << 8));
}

static int inet_aton(const char *cp, struct in_addr *inp)
{
    (void)cp;
    if (inp) {
        inp->s_addr = 0x6401A8C0u;
    }
    return 1;
}

static int   s_mock_next_sock     = 7;
static int   s_mac_calls          = 0;
static int   s_sendto_calls       = 0;
static char  s_last_sent_pkt[1200];
static char  s_first_sent_pkt[1200];   /* first packet since setUp() */
static int   s_orig_vprintf_calls = 0;
static bool  s_reenter_on_sendto  = false;

static vprintf_like_t s_installed_hook = NULL;

static int orig_vprintf_stub(const char *fmt, va_list args)
{
    s_orig_vprintf_calls++;
    char discard[64];
    return vsnprintf(discard, sizeof(discard), fmt, args);
}

static vprintf_like_t esp_log_set_vprintf(vprintf_like_t fn)
{
    s_installed_hook = fn;
    return orig_vprintf_stub;
}

static esp_err_t esp_read_mac(uint8_t *mac, esp_mac_type_t type)
{
    (void)type;
    s_mac_calls++;
    mac[0] = 0x10;
    mac[1] = 0x20;
    mac[2] = 0x30;
    mac[3] = 0xAA;
    mac[4] = 0xBB;
    mac[5] = 0xCC;
    return ESP_OK;
}

static int lwip_socket(int domain, int type, int protocol)
{
    (void)domain;
    (void)type;
    (void)protocol;
    return s_mock_next_sock;
}

static int lwip_fcntl(int s, int cmd, int val)
{
    (void)s;
    (void)cmd;
    (void)val;
    return 0;
}

static void invoke_hook(const char *fmt, ...);

static int lwip_sendto(int s, const void *data, size_t size, int flags,
                       const struct sockaddr *to, size_t tolen)
{
    (void)s;
    (void)flags;
    (void)to;
    (void)tolen;
    s_sendto_calls++;
    size_t copy_len = size < sizeof(s_last_sent_pkt) - 1 ? size : sizeof(s_last_sent_pkt) - 1;
    memcpy(s_last_sent_pkt, data, copy_len);
    s_last_sent_pkt[copy_len] = '\0';
    if (s_first_sent_pkt[0] == '\0') {
        memcpy(s_first_sent_pkt, s_last_sent_pkt, copy_len + 1);
    }

    if (s_reenter_on_sendto) {
        s_reenter_on_sendto = false;
        invoke_hook("W (100) nested: recursive log inside sendto\n");
    }
    return (int)size;
}

#include "syslog_client.c"

static void invoke_hook(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    syslog_vprintf_hook(fmt, ap);
    va_end(ap);
}

void setUp(void)
{
    s_mock_next_sock     = 7;
    s_mac_calls          = 0;
    s_sendto_calls       = 0;
    s_orig_vprintf_calls = 0;
    s_reenter_on_sendto  = false;
    s_last_sent_pkt[0]   = '\0';
    s_first_sent_pkt[0]  = '\0';
    s_sock               = -1;
    s_orig_vprintf       = orig_vprintf_stub;
    atomic_flag_clear(&s_busy);
    atomic_store(&s_dropped, 0);
}

void tearDown(void) {}

/* BUG-25: ESP log level → syslog severity mapping */
void test_syslog_severity_error(void)
{
    TEST_ASSERT_EQUAL_INT(3, esp_level_to_severity('E'));
}

void test_syslog_severity_warn(void)
{
    TEST_ASSERT_EQUAL_INT(4, esp_level_to_severity('W'));
}

void test_syslog_severity_info(void)
{
    TEST_ASSERT_EQUAL_INT(6, esp_level_to_severity('I'));
}

void test_syslog_severity_debug(void)
{
    TEST_ASSERT_EQUAL_INT(7, esp_level_to_severity('D'));
}

void test_syslog_severity_verbose(void)
{
    TEST_ASSERT_EQUAL_INT(7, esp_level_to_severity('V'));
}

void test_syslog_severity_unknown(void)
{
    /* Unknown level chars default to informational (6) */
    TEST_ASSERT_EQUAL_INT(6, esp_level_to_severity('?'));
}

/* BUG-25: RFC 5424 priority byte calculation */
void test_syslog_priority_field(void)
{
    /* local0 facility=16, info severity=6 → PRI = (16<<3)|6 = 134 */
    char buf[256];
    syslog_format_message(buf, sizeof(buf), "alurix-AABBCC", 6, "hello");
    TEST_ASSERT_TRUE(buf[0] == '<');
    TEST_ASSERT_TRUE(strncmp(buf, "<134>", 5) == 0);
}

/* BUG-25: Message format matches expected pattern */
void test_syslog_message_format(void)
{
    char buf[256];
    int n = syslog_format_message(buf, sizeof(buf), "alurix-AABBCC", 6, "test message");
    TEST_ASSERT_GREATER_THAN(0, n);
    /* Must start with priority */
    TEST_ASSERT_TRUE(buf[0] == '<');
    /* Must contain the hostname */
    TEST_ASSERT_NOT_NULL(strstr(buf, "alurix-AABBCC"));
    /* Must contain the message */
    TEST_ASSERT_NOT_NULL(strstr(buf, "test message"));
    /* Must contain version field */
    TEST_ASSERT_NOT_NULL(strstr(buf, ">1 "));
}

/* BUG-25: Hostname format uses last 3 MAC octets */
void test_syslog_hostname_format(void)
{
    char buf[256];
    syslog_format_message(buf, sizeof(buf), "alurix-112233", 6, "msg");
    TEST_ASSERT_NOT_NULL(strstr(buf, "alurix-112233"));
}

/* BUG-25: Truncation — buffer too small */
void test_syslog_message_truncation(void)
{
    char buf[10];
    /* snprintf returns number that WOULD have been written */
    int n = syslog_format_message(buf, sizeof(buf), "host", 6, "long message that gets cut");
    /* Result should be truncated but buffer should be NUL-terminated */
    TEST_ASSERT_EQUAL_CHAR('\0', buf[9]);
    TEST_ASSERT_GREATER_THAN((int)sizeof(buf), n); /* would-be length > buffer */
}

/* CW-15: syslog_client_init caches MAC/hostname once and hook uses static buffers */
void test_syslog_init_caches_mac_once_and_hook_sends_packet(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, syslog_client_init());
    TEST_ASSERT_EQUAL_INT(1, s_mac_calls);

    invoke_hook("E (42) wifi: connection lost (%d)\n", 201);
    invoke_hook("I (43) wifi: reconnecting\n");

    /* esp_read_mac must NOT be called again on each log line */
    TEST_ASSERT_EQUAL_INT(1, s_mac_calls);
    TEST_ASSERT_EQUAL_INT(2, s_sendto_calls);
    TEST_ASSERT_NOT_NULL(strstr(s_last_sent_pkt, "<134>1 - alurix-AABBCC - - - - I (43) wifi: reconnecting"));
}

/* CW-15: re-entrant / concurrent vprintf call while s_busy is held does not
 * corrupt the static packet buffer and still forwards to UART vprintf. */
void test_syslog_reentrant_hook_drops_udp_without_corrupting_buffer(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, syslog_client_init());
    s_sendto_calls = 0;
    s_orig_vprintf_calls = 0;
    s_reenter_on_sendto = true;

    invoke_hook("E (99) ota: outer error message\n");

    /* Both outer and inner calls reached UART vprintf, but only outer sent UDP */
    TEST_ASSERT_EQUAL_INT(2, s_orig_vprintf_calls);
    TEST_ASSERT_EQUAL_INT(1, s_sendto_calls);
    TEST_ASSERT_NOT_NULL(strstr(s_last_sent_pkt, "outer error message"));
}

/* CW-15: the UART handler runs first and reads the va_list; the packet must
 * still carry the formatted arguments. Before the fix the hook va_copy'd the
 * list after s_orig_vprintf had consumed it — harmless where va_list is a
 * pointer passed by value (RISC-V, Apple arm64), garbage where it is an array
 * (x86-64 System V, the Linux CI runner). */
void test_syslog_packet_carries_the_formatted_arguments(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, syslog_client_init());
    invoke_hook("E (42) wifi: connection lost (reason %d, %s)\n", 201, "auth expired");
    TEST_ASSERT_EQUAL_INT(1, s_sendto_calls);
    TEST_ASSERT_EQUAL_STRING(
        "<131>1 - alurix-AABBCC - - - - E (42) wifi: connection lost (reason 201, auth expired)\n",
        s_last_sent_pkt);
}

/* CW-15: a line dropped because the buffers were busy is reported by the
 * next line that gets through, so the gap in the remote log is visible. */
void test_syslog_dropped_line_is_reported_by_the_next_send(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, syslog_client_init());
    s_reenter_on_sendto = true;
    invoke_hook("E (99) ota: outer error message\n");   /* the nested line drops */
    TEST_ASSERT_EQUAL_INT(1, s_sendto_calls);

    invoke_hook("I (100) ota: next line\n");
    TEST_ASSERT_EQUAL_INT(3, s_sendto_calls);       /* notice, then the line */
    TEST_ASSERT_NOT_NULL(strstr(s_last_sent_pkt, "I (100) ota: next line"));

    invoke_hook("I (101) ota: after\n");
    TEST_ASSERT_EQUAL_INT(4, s_sendto_calls);       /* the count was reset */
}

/* The notice itself: severity warning, the count in the text. */
void test_syslog_drop_notice_names_the_count(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, syslog_client_init());
    atomic_store(&s_dropped, 3);
    invoke_hook("I (5) x: y\n");
    TEST_ASSERT_EQUAL_INT(2, s_sendto_calls);
    TEST_ASSERT_EQUAL_UINT(0, atomic_load(&s_dropped));
    TEST_ASSERT_NOT_NULL(strstr(s_first_sent_pkt,
        "<132>1 - alurix-AABBCC - - - - W syslog: 3 line(s) not forwarded"));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_syslog_severity_error);
    RUN_TEST(test_syslog_severity_warn);
    RUN_TEST(test_syslog_severity_info);
    RUN_TEST(test_syslog_severity_debug);
    RUN_TEST(test_syslog_severity_verbose);
    RUN_TEST(test_syslog_severity_unknown);
    RUN_TEST(test_syslog_priority_field);
    RUN_TEST(test_syslog_message_format);
    RUN_TEST(test_syslog_hostname_format);
    RUN_TEST(test_syslog_message_truncation);
    RUN_TEST(test_syslog_init_caches_mac_once_and_hook_sends_packet);
    RUN_TEST(test_syslog_reentrant_hook_drops_udp_without_corrupting_buffer);
    RUN_TEST(test_syslog_packet_carries_the_formatted_arguments);
    RUN_TEST(test_syslog_dropped_line_is_reported_by_the_next_send);
    RUN_TEST(test_syslog_drop_notice_names_the_count);
    return UNITY_END();
}
