// SPDX-License-Identifier: GPL-3.0-only
/**
 * Alurix Smart Lamp Kit — Captive DNS reply builder (BUG-321 / BUG-323)
 *
 * See dns_reply.h. Pure: no logging, no allocation, no IDF dependency.
 */

#include "dns_reply.h"

#include <string.h>

size_t dns_reply_build(const uint8_t *query, size_t qlen, const uint8_t ip[4],
                       uint8_t *out, size_t out_cap, dns_reply_info_t *info)
{
    dns_reply_info_t local;
    if (info == NULL) {
        info = &local;
    }
    memset(info, 0, sizeof(*info));

    if (query == NULL || ip == NULL || out == NULL || qlen < DNS_REPLY_HEADER_LEN) {
        return 0;   /* runt: not even a header */
    }

    /* Walk QNAME once: find where the question ends, and keep a dotted copy
     * for the log line. A label that runs past the datagram, or a name with
     * no terminator, is a truncated question and gets no reply. */
    size_t i = DNS_REPLY_HEADER_LEN;
    size_t qn = 0;
    int terminated = 0;
    while (i < qlen) {
        uint8_t ll = query[i];
        if (ll == 0) {
            i++;
            terminated = 1;
            break;
        }
        if (ll >= 0xC0) {
            /* Compression pointer: two bytes, ends the name. */
            if (i + 2 > qlen) {
                break;
            }
            if (qn + 5 < sizeof(info->qname)) {
                memcpy(info->qname + qn, "<ptr>", 5);
                qn += 5;
            }
            i += 2;
            terminated = 1;
            break;
        }
        if (i + 1 + ll > qlen) {
            break;   /* label overruns the datagram */
        }
        if (qn > 0 && qn + 1 < sizeof(info->qname)) {
            info->qname[qn++] = '.';
        }
        for (uint8_t j = 0; j < ll && qn + 1 < sizeof(info->qname); j++) {
            info->qname[qn++] = (char)query[i + 1 + j];
        }
        i += 1 + ll;
    }
    info->qname[qn] = '\0';

    if (!terminated || i + 4 > qlen) {
        return 0;   /* truncated question: no QTYPE/QCLASS to answer */
    }
    size_t qend = i + 4;
    info->qtype = (uint16_t)((query[i] << 8) | query[i + 1]);

    /* Reply = header + question. Anything the client sent after the
     * question (an EDNS0 OPT record, typically) is deliberately not copied:
     * ARCOUNT says 0 and the bytes are absent, so they agree. */
    if (qend > out_cap) {
        return 0;
    }
    memcpy(out, query, qend);
    out[2] = (uint8_t)(0x84 | (query[2] & 0x01));   /* QR=1, AA=1, keep RD */
    out[3] = 0x00;                                   /* RA=0, RCODE=0 */
    /* QDCOUNT (bytes 4-5) is preserved — zeroing it makes a malformed reply. */
    out[6] = 0; out[7] = 0;     /* ANCOUNT */
    out[8] = 0; out[9] = 0;     /* NSCOUNT */
    out[10] = 0; out[11] = 0;   /* ARCOUNT */

    if (info->qtype != 1) {
        /* AAAA / HTTPS / SVCB / …: NOERROR, no answer (NODATA). The client
         * moves on to its A query instead of waiting for a timeout. */
        info->kind = DNS_REPLY_NODATA;
        return qend;
    }

    if (qend + DNS_REPLY_ANSWER_LEN > out_cap) {
        return 0;
    }
    out[7] = 1;   /* ANCOUNT = 1 */
    uint8_t *a = out + qend;
    a[0] = 0xC0; a[1] = 0x0C;          /* name: pointer to the question at offset 12 */
    a[2] = 0x00; a[3] = 0x01;          /* type A */
    a[4] = 0x00; a[5] = 0x01;          /* class IN */
    a[6] = 0; a[7] = 0; a[8] = 0; a[9] = 0;   /* TTL 0: never cache the captive answer */
    a[10] = 0x00; a[11] = 0x04;        /* RDLENGTH 4 */
    memcpy(a + 12, ip, 4);
    info->kind = DNS_REPLY_A;
    return qend + DNS_REPLY_ANSWER_LEN;
}
