// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Captive DNS reply builder (BUG-321 / BUG-323)
 *
 * The pure half of the captive DNS servers: one function from the bytes of a
 * received query to the bytes of the reply, no sockets and no ESP-IDF
 * headers, so it compiles and runs on the host
 * (firmware/tests/host/test_dns_reply.c). Each firmware's dns_server.c owns
 * the socket loop and the logging and calls this for every datagram — the
 * setup portal's, and since BUG-361 custom-wifi's, which had been an older
 * copy carrying the same appended-answer defect.
 *
 * Why it exists: the server used to build its reply by appending the answer
 * to the END of the received datagram. That is only right when the query
 * carried nothing after the question. A modern resolver attaches an EDNS0
 * OPT record (11 bytes in the Additional section), and the old reply then
 * read header + question + OPT + answer with ANCOUNT=1 — so the client
 * parsed the OPT record as the one answer and never saw the address
 * (BUG-321). Nothing tested the bytes, at any layer (BUG-323).
 *
 * The reply is now header + question + answer, and ARCOUNT is 0: the OPT
 * record is not echoed, which is the legal "I do not speak EDNS" reply and
 * every resolver handles it.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DNS_REPLY_HEADER_LEN 12
#define DNS_REPLY_ANSWER_LEN 16   /* name pointer + type + class + TTL + rdlen + IPv4 */
#define DNS_REPLY_QNAME_MAX  128  /* dotted name kept for the log line */

typedef enum {
    DNS_REPLY_DROP = 0,   /**< Runt or truncated question: nothing is sent */
    DNS_REPLY_A,          /**< A query: answered with the AP address */
    DNS_REPLY_NODATA,     /**< Any other type: NOERROR with no answer */
} dns_reply_kind_t;

/** What the builder decoded, for the caller's log line. */
typedef struct {
    dns_reply_kind_t kind;
    uint16_t qtype;                    /**< 0 when the question was truncated */
    char qname[DNS_REPLY_QNAME_MAX];   /**< dotted; "<ptr>" marks a compression pointer */
} dns_reply_info_t;

/**
 * Build the reply to one captive-DNS query.
 *
 * @param query    The received datagram.
 * @param qlen     Its length.
 * @param ip       The AP's IPv4 address, four bytes in network order.
 * @param out      Reply buffer. Must not alias @p query.
 * @param out_cap  Its capacity; qlen + DNS_REPLY_ANSWER_LEN is always enough.
 * @param info     Optional; filled with what was decoded (also on DROP).
 * @return Reply length to send, or 0 to send nothing (runt, truncated
 *         question, or @p out too small).
 */
size_t dns_reply_build(const uint8_t *query, size_t qlen, const uint8_t ip[4],
                       uint8_t *out, size_t out_cap, dns_reply_info_t *info);

#ifdef __cplusplus
}
#endif
