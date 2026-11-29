// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Captive DNS reply builder tests (BUG-321 / BUG-323)
 *
 * The portal's captive DNS answered every A query by appending a 16-byte
 * answer to the end of the RECEIVED datagram. With an EDNS0 OPT record in
 * the query (routine on modern resolvers) the client's own OPT bytes sat
 * between the question and the answer, so a resolver reading ANCOUNT=1
 * records after the question parsed the OPT record as the answer and never
 * saw the address. The firmware logged "-> A record" either way.
 *
 * These tests parse each reply the way a resolver does — header, walk the
 * question, then read ANCOUNT answers from where the question ends — so the
 * assertion is on what a client would see, not on what the builder intended.
 */
#include "unity.h"
#include "dns_reply.h"

#include <string.h>
#include <stdint.h>

static const uint8_t AP_IP[4] = { 192, 168, 4, 1 };

/* ---- query construction ---- */

static size_t put_name(uint8_t *buf, const char *dotted)
{
    size_t n = 0;
    const char *p = dotted;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t ll = dot ? (size_t)(dot - p) : strlen(p);
        buf[n++] = (uint8_t)ll;
        memcpy(buf + n, p, ll);
        n += ll;
        p += ll;
        if (*p == '.') p++;
    }
    buf[n++] = 0;
    return n;
}

/** Standard query: id 0x1234, RD=1, one question, optional EDNS0 OPT. */
static size_t build_query(uint8_t *buf, const char *name, uint16_t qtype, int edns0)
{
    memset(buf, 0, 512);
    buf[0] = 0x12; buf[1] = 0x34;
    buf[2] = 0x01; buf[3] = 0x00;          /* RD=1 */
    buf[5] = 1;                            /* QDCOUNT */
    buf[11] = edns0 ? 1 : 0;               /* ARCOUNT */
    size_t n = 12 + put_name(buf + 12, name);
    buf[n++] = (uint8_t)(qtype >> 8); buf[n++] = (uint8_t)qtype;
    buf[n++] = 0; buf[n++] = 1;            /* class IN */
    if (edns0) {
        /* OPT: root name, TYPE 41, CLASS = UDP payload 4096, TTL 0, RDLEN 0 */
        static const uint8_t opt[11] = { 0x00, 0x00, 0x29, 0x10, 0x00, 0, 0, 0, 0, 0x00, 0x00 };
        memcpy(buf + n, opt, sizeof(opt));
        n += sizeof(opt);
    }
    return n;
}

/* ---- resolver-side parsing ---- */

typedef struct {
    uint16_t id, flags, qd, an, ns, ar;
    size_t question_end;
    uint16_t first_answer_type;   /* type of the first record after the question */
    uint8_t  first_answer_ip[4];
    uint32_t first_answer_ttl;
    size_t   trailing;            /* bytes left after the records the counts announce */
} parsed_t;

static size_t skip_name(const uint8_t *b, size_t len, size_t i)
{
    while (i < len) {
        uint8_t ll = b[i];
        if (ll == 0) return i + 1;
        if (ll >= 0xC0) return i + 2;
        i += 1 + ll;
    }
    return len;
}

static void parse_as_resolver(const uint8_t *b, size_t len, parsed_t *p)
{
    memset(p, 0, sizeof(*p));
    TEST_ASSERT_TRUE_MESSAGE(len >= 12, "reply shorter than a header");
    p->id = (uint16_t)((b[0] << 8) | b[1]);
    p->flags = (uint16_t)((b[2] << 8) | b[3]);
    p->qd = (uint16_t)((b[4] << 8) | b[5]);
    p->an = (uint16_t)((b[6] << 8) | b[7]);
    p->ns = (uint16_t)((b[8] << 8) | b[9]);
    p->ar = (uint16_t)((b[10] << 8) | b[11]);
    size_t i = 12;
    for (int q = 0; q < p->qd; q++) {
        i = skip_name(b, len, i) + 4;
    }
    p->question_end = i;
    size_t records = (size_t)p->an + p->ns + p->ar;
    for (size_t r = 0; r < records; r++) {
        i = skip_name(b, len, i);
        TEST_ASSERT_TRUE_MESSAGE(i + 10 <= len, "record header past end of reply");
        uint16_t type = (uint16_t)((b[i] << 8) | b[i + 1]);
        uint32_t ttl = ((uint32_t)b[i + 4] << 24) | ((uint32_t)b[i + 5] << 16) |
                       ((uint32_t)b[i + 6] << 8) | b[i + 7];
        uint16_t rdlen = (uint16_t)((b[i + 8] << 8) | b[i + 9]);
        if (r == 0) {
            p->first_answer_type = type;
            p->first_answer_ttl = ttl;
            if (type == 1 && rdlen == 4) memcpy(p->first_answer_ip, b + i + 10, 4);
        }
        i += 10 + rdlen;
    }
    TEST_ASSERT_TRUE_MESSAGE(i <= len, "records overrun the reply");
    p->trailing = len - i;
}

/* ---- fixtures ---- */

static uint8_t q[512];
static uint8_t r[512 + DNS_REPLY_ANSWER_LEN];
static dns_reply_info_t info;

void setUp(void)
{
    memset(q, 0xAA, sizeof(q));
    memset(r, 0x55, sizeof(r));
    memset(&info, 0, sizeof(info));
}
void tearDown(void) {}

/* ================================================================== */

static void test_plain_a_query_gets_the_ap_address(void)
{
    size_t qlen = build_query(q, "captive.apple.com", 1, 0);
    TEST_ASSERT_EQUAL(35, (int)qlen);   /* the byte count seen on the iPhone probe */
    size_t n = dns_reply_build(q, qlen, AP_IP, r, sizeof(r), &info);
    TEST_ASSERT_EQUAL(51, (int)n);
    TEST_ASSERT_EQUAL(DNS_REPLY_A, info.kind);
    TEST_ASSERT_EQUAL_UINT16(1, info.qtype);
    TEST_ASSERT_EQUAL_STRING("captive.apple.com", info.qname);

    parsed_t p;
    parse_as_resolver(r, n, &p);
    TEST_ASSERT_EQUAL_HEX16(0x1234, p.id);
    TEST_ASSERT_EQUAL_HEX16(0x8500, p.flags);   /* QR, AA, RD kept; RA=0; NOERROR */
    TEST_ASSERT_EQUAL_UINT16(1, p.qd);
    TEST_ASSERT_EQUAL_UINT16(1, p.an);
    TEST_ASSERT_EQUAL_UINT16(0, p.ns);
    TEST_ASSERT_EQUAL_UINT16(0, p.ar);
    TEST_ASSERT_EQUAL(35, (int)p.question_end);
    TEST_ASSERT_EQUAL_UINT16(1, p.first_answer_type);
    TEST_ASSERT_EQUAL_MEMORY(AP_IP, p.first_answer_ip, 4);
    TEST_ASSERT_EQUAL_UINT32(0, p.first_answer_ttl);   /* never cached */
    TEST_ASSERT_EQUAL(0, (int)p.trailing);
}

static void test_edns0_a_query_gets_a_parsable_a_record(void)
{
    /* BUG-321 as filed: the same query plus an OPT record. The reply must
     * be the SAME 51 bytes as without it — the OPT is dropped, ARCOUNT is 0,
     * and the first record a resolver reads after the question is the A. */
    size_t qlen = build_query(q, "captive.apple.com", 1, 1);
    TEST_ASSERT_EQUAL(46, (int)qlen);
    size_t n = dns_reply_build(q, qlen, AP_IP, r, sizeof(r), &info);
    TEST_ASSERT_EQUAL(51, (int)n);

    parsed_t p;
    parse_as_resolver(r, n, &p);
    TEST_ASSERT_EQUAL_UINT16(1, p.an);
    TEST_ASSERT_EQUAL_UINT16(0, p.ar);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(1, p.first_answer_type,
        "the first record after the question must be the A, not the client's OPT (type 41)");
    TEST_ASSERT_EQUAL_MEMORY(AP_IP, p.first_answer_ip, 4);
    TEST_ASSERT_EQUAL(0, (int)p.trailing);

    /* Byte-identical to the no-EDNS reply: the OPT contributes nothing. */
    uint8_t q2[512], r2[512 + DNS_REPLY_ANSWER_LEN];
    size_t qlen2 = build_query(q2, "captive.apple.com", 1, 0);
    size_t n2 = dns_reply_build(q2, qlen2, AP_IP, r2, sizeof(r2), NULL);
    TEST_ASSERT_EQUAL(n2, n);
    TEST_ASSERT_EQUAL_MEMORY(r2, r, n);
}

static void test_non_a_query_gets_nodata_that_ends_at_the_question(void)
{
    /* AAAA with EDNS0 — the milder BUG-321 instance: the old NODATA reply
     * zeroed ARCOUNT but still transmitted the OPT bytes after the question. */
    size_t qlen = build_query(q, "connectivitycheck.gstatic.com", 28, 1);
    size_t n = dns_reply_build(q, qlen, AP_IP, r, sizeof(r), &info);
    TEST_ASSERT_EQUAL(DNS_REPLY_NODATA, info.kind);
    TEST_ASSERT_EQUAL_UINT16(28, info.qtype);
    TEST_ASSERT_EQUAL_STRING("connectivitycheck.gstatic.com", info.qname);

    parsed_t p;
    parse_as_resolver(r, n, &p);
    TEST_ASSERT_EQUAL_HEX16(0x8500, p.flags);   /* NOERROR, not NXDOMAIN */
    TEST_ASSERT_EQUAL_UINT16(1, p.qd);
    TEST_ASSERT_EQUAL_UINT16(0, p.an);
    TEST_ASSERT_EQUAL_UINT16(0, p.ar);
    TEST_ASSERT_EQUAL(p.question_end, n);   /* nothing after the question */
    TEST_ASSERT_EQUAL(0, (int)p.trailing);
}

static void test_https_and_svcb_types_are_nodata_too(void)
{
    size_t qlen = build_query(q, "www.example.com", 65, 0);   /* HTTPS */
    size_t n = dns_reply_build(q, qlen, AP_IP, r, sizeof(r), &info);
    TEST_ASSERT_EQUAL(DNS_REPLY_NODATA, info.kind);
    TEST_ASSERT_EQUAL(qlen, n);
    qlen = build_query(q, "www.example.com", 64, 0);          /* SVCB */
    n = dns_reply_build(q, qlen, AP_IP, r, sizeof(r), &info);
    TEST_ASSERT_EQUAL(DNS_REPLY_NODATA, info.kind);
    TEST_ASSERT_EQUAL(qlen, n);
}

static void test_rd_flag_is_preserved_and_ra_never_set(void)
{
    size_t qlen = build_query(q, "a.b", 1, 0);
    q[2] = 0x00;   /* RD=0 */
    size_t n = dns_reply_build(q, qlen, AP_IP, r, sizeof(r), NULL);
    TEST_ASSERT_EQUAL_HEX8(0x84, r[2]);
    TEST_ASSERT_EQUAL_HEX8(0x00, r[3]);
    q[2] = 0x01;   /* RD=1 */
    n = dns_reply_build(q, qlen, AP_IP, r, sizeof(r), NULL);
    TEST_ASSERT_EQUAL_HEX8(0x85, r[2]);
    TEST_ASSERT_EQUAL_HEX8(0x00, r[3]);
    (void)n;
}

static void test_compression_pointer_in_qname_ends_the_name(void)
{
    /* A name written as a pointer (unusual in a question, legal in the
     * format): two bytes, then QTYPE/QCLASS. */
    memset(q, 0, 512);
    q[0] = 0x00; q[1] = 0x01; q[2] = 0x01; q[5] = 1;
    q[12] = 0xC0; q[13] = 0x0C;
    q[14] = 0; q[15] = 1; q[16] = 0; q[17] = 1;
    size_t n = dns_reply_build(q, 18, AP_IP, r, sizeof(r), &info);
    TEST_ASSERT_EQUAL(18 + DNS_REPLY_ANSWER_LEN, (int)n);
    TEST_ASSERT_EQUAL(DNS_REPLY_A, info.kind);
    TEST_ASSERT_EQUAL_STRING("<ptr>", info.qname);
}

static void test_runt_and_truncated_queries_are_dropped(void)
{
    /* Shorter than a header. */
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(q, 11, AP_IP, r, sizeof(r), &info));
    TEST_ASSERT_EQUAL(DNS_REPLY_DROP, info.kind);

    /* A header and a name with no terminator. */
    size_t qlen = build_query(q, "captive.apple.com", 1, 0);
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(q, 20, AP_IP, r, sizeof(r), &info));
    TEST_ASSERT_EQUAL(DNS_REPLY_DROP, info.kind);

    /* Name complete, QTYPE/QCLASS missing (the old code answered this with
     * qtype 0 → a NODATA reply to a question it never saw). */
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(q, qlen - 2, AP_IP, r, sizeof(r), &info));
    TEST_ASSERT_EQUAL(DNS_REPLY_DROP, info.kind);
    TEST_ASSERT_EQUAL_UINT16(0, info.qtype);

    /* A label length that overruns the datagram. */
    build_query(q, "captive.apple.com", 1, 0);
    q[12] = 60;
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(q, qlen, AP_IP, r, sizeof(r), &info));

    /* A pointer with only one of its two bytes present. */
    memset(q, 0, 512);
    q[5] = 1; q[12] = 0xC0;
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(q, 13, AP_IP, r, sizeof(r), &info));
}

static void test_output_buffer_too_small_is_dropped_not_overrun(void)
{
    size_t qlen = build_query(q, "captive.apple.com", 1, 0);
    memset(r, 0x55, sizeof(r));
    /* Room for the question but not the answer. */
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(q, qlen, AP_IP, r, qlen + 15, &info));
    TEST_ASSERT_EQUAL_HEX8(0x55, r[qlen + 15]);   /* untouched past the cap */
    /* Not even room for the question. */
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(q, qlen, AP_IP, r, qlen - 1, &info));
    /* NODATA needs only the question's worth. */
    qlen = build_query(q, "captive.apple.com", 28, 0);
    TEST_ASSERT_EQUAL(qlen, dns_reply_build(q, qlen, AP_IP, r, qlen, &info));
}

static void test_null_arguments_are_rejected(void)
{
    size_t qlen = build_query(q, "a.b", 1, 0);
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(NULL, qlen, AP_IP, r, sizeof(r), &info));
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(q, qlen, NULL, r, sizeof(r), &info));
    TEST_ASSERT_EQUAL(0, (int)dns_reply_build(q, qlen, AP_IP, NULL, sizeof(r), &info));
    /* info is optional */
    TEST_ASSERT_EQUAL((int)qlen + DNS_REPLY_ANSWER_LEN,
                      (int)dns_reply_build(q, qlen, AP_IP, r, sizeof(r), NULL));
}

static void test_long_qname_is_truncated_in_the_log_copy_only(void)
{
    /* A 200-character name still gets a correct reply; only the dotted copy
     * for the log line is bounded. */
    char name[256] = {0};
    for (int i = 0; i < 6; i++) {
        strcat(name, "abcdefghijklmnopqrstuvwxyz0123456");   /* 33 chars */
        if (i < 5) strcat(name, ".");
    }
    size_t qlen = build_query(q, name, 1, 1);
    size_t n = dns_reply_build(q, qlen, AP_IP, r, sizeof(r), &info);
    TEST_ASSERT_EQUAL(DNS_REPLY_A, info.kind);
    TEST_ASSERT_TRUE(strlen(info.qname) < DNS_REPLY_QNAME_MAX);
    parsed_t p;
    parse_as_resolver(r, n, &p);
    TEST_ASSERT_EQUAL_UINT16(1, p.first_answer_type);
    TEST_ASSERT_EQUAL_MEMORY(AP_IP, p.first_answer_ip, 4);
    TEST_ASSERT_EQUAL(0, (int)p.trailing);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_plain_a_query_gets_the_ap_address);
    RUN_TEST(test_edns0_a_query_gets_a_parsable_a_record);
    RUN_TEST(test_non_a_query_gets_nodata_that_ends_at_the_question);
    RUN_TEST(test_https_and_svcb_types_are_nodata_too);
    RUN_TEST(test_rd_flag_is_preserved_and_ra_never_set);
    RUN_TEST(test_compression_pointer_in_qname_ends_the_name);
    RUN_TEST(test_runt_and_truncated_queries_are_dropped);
    RUN_TEST(test_output_buffer_too_small_is_dropped_not_overrun);
    RUN_TEST(test_null_arguments_are_rejected);
    RUN_TEST(test_long_qname_is_truncated_in_the_log_copy_only);
    return UNITY_END();
}
