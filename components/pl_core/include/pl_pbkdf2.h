/*
 * PBKDF2-HMAC-SHA256 (RFC 8018) on a caller's SHA-256 block function: the SHA
 * peripheral on the device, plain C in the host tests.
 *
 * ESP-IDF's versions rebuild the HMAC key blocks in every iteration (6.x also
 * allocates). Here they are hashed once and the state after them is reused,
 * so an iteration is two SHA-256 blocks instead of four.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_SHA256_LEN   32
#define PL_SHA256_BLOCK 64

typedef struct {
    /* Called around runs of block(). Shared hardware is given up between runs,
     * so others (TLS) wait a few hundred blocks at most. May be NULL. */
    void (*acquire)(void);
    void (*release)(void);
    /* Hash one block into state: PL_SHA256_LEN bytes, in the byte order of a
     * finished digest. first: start a new hash, whatever state holds. Both
     * pointers are 4-byte aligned. */
    void (*block)(uint8_t *state, const uint8_t *data, bool first);
} pl_sha256_hw_t;

/* Derive a 32-byte key. Any password and salt length; iterations >= 1. */
void pl_pbkdf2_sha256(const pl_sha256_hw_t *hw, const void *pw, size_t pw_len, const void *salt, size_t salt_len,
                      uint32_t iterations, uint8_t out[PL_SHA256_LEN]);

#ifdef __cplusplus
}
#endif
