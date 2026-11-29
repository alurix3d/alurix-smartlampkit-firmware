// SPDX-License-Identifier: GPL-3.0-only
/**
 * Mock mbedtls/sha256.h for host unit tests (BUG-250).
 *
 * Prototypes only. Tests that need real digests link
 * stubs/mbedtls_sha256_host.c, a genuine SHA-256 implementation with
 * this API — so the shared OTA engine's accumulate-across-chunks and
 * verify logic is exercised against real hash values.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[8];
    uint64_t total_len;
    uint8_t buffer[64];
    size_t buffer_len;
} mbedtls_sha256_context;

void mbedtls_sha256_init(mbedtls_sha256_context *ctx);
void mbedtls_sha256_free(mbedtls_sha256_context *ctx);
int mbedtls_sha256_starts(mbedtls_sha256_context *ctx, int is224);
int mbedtls_sha256_update(mbedtls_sha256_context *ctx,
                          const unsigned char *input, size_t ilen);
int mbedtls_sha256_finish(mbedtls_sha256_context *ctx, unsigned char output[32]);
