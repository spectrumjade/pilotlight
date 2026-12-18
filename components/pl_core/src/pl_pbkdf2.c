#include "pl_pbkdf2.h"
#include <string.h>

#define LEN PL_SHA256_LEN
#define BLK PL_SHA256_BLOCK
#define ITERATIONS_PER_RUN 100      /* between acquire() and release() */

typedef struct {
    _Alignas(4) uint8_t state[LEN];
    _Alignas(4) uint8_t buf[BLK];
    size_t used;                    /* bytes waiting in buf */
    uint64_t total;                 /* bytes hashed, with those */
    bool started;                   /* state is in use */
} sha_t;

/* memset() that the compiler can't drop */
static void wipe(void *p, size_t n) {
    volatile uint8_t *v = p;
    while (n--) *v++ = 0;
}

static void flush(const pl_sha256_hw_t *hw, sha_t *s) {
    hw->block(s->state, s->buf, !s->started);
    s->started = true;
    s->used = 0;
}

static void update(const pl_sha256_hw_t *hw, sha_t *s, const void *data, size_t n) {
    const uint8_t *p = data;
    while (n) {
        size_t k = BLK - s->used < n ? BLK - s->used : n;
        memcpy(s->buf + s->used, p, k);
        s->used += k;
        s->total += k;
        p += k;
        n -= k;
        if (s->used == BLK) flush(hw, s);
    }
}

/* Padding and length; the digest is then in s->state. */
static void finish(const pl_sha256_hw_t *hw, sha_t *s) {
    uint64_t bits = s->total * 8;
    uint8_t pad[BLK + 8] = { 0x80 };
    size_t n = (s->used < BLK - 8 ? BLK - 8 : 2 * BLK - 8) - s->used;
    for (int i = 0; i < 8; i++) pad[n + i] = (uint8_t)(bits >> (56 - 8 * i));
    update(hw, s, pad, n + 8);
}

void pl_pbkdf2_sha256(const pl_sha256_hw_t *hw, const void *pw, size_t pw_len, const void *salt, size_t salt_len,
                      uint32_t iterations, uint8_t out[PL_SHA256_LEN]) {
    static const uint8_t block_1[4] = { 0, 0, 0, 1 };
    _Alignas(4) uint8_t key[BLK] = { 0 };
    _Alignas(4) uint8_t inner[LEN], outer[LEN];     /* states after the key blocks */
    _Alignas(4) uint8_t st[LEN];
    _Alignas(4) uint8_t msg[BLK] = { 0 };
    sha_t s;

    if (hw->acquire) hw->acquire();

    /* The HMAC key: the password, or its hash if longer than a block */
    if (pw_len > BLK) {
        memset(&s, 0, sizeof(s));
        update(hw, &s, pw, pw_len);
        finish(hw, &s);
        memcpy(key, s.state, LEN);
    } else if (pw_len) {
        memcpy(key, pw, pw_len);
    }
    for (int i = 0; i < BLK; i++) key[i] ^= 0x36;
    hw->block(inner, key, true);
    for (int i = 0; i < BLK; i++) key[i] ^= 0x36 ^ 0x5c;
    hw->block(outer, key, true);

    /* Every later message is one digest after one key block, so it fits in one
     * block with constant padding: 0x80 and the length, 96 bytes = 768 bits. */
    msg[LEN] = 0x80;
    msg[BLK - 2] = 768 >> 8;
    msg[BLK - 1] = 768 & 0xff;

    /* U1 = HMAC(password, salt || 1) */
    memset(&s, 0, sizeof(s));
    memcpy(s.state, inner, LEN);
    s.total = BLK;
    s.started = true;
    update(hw, &s, salt, salt_len);
    update(hw, &s, block_1, sizeof(block_1));
    finish(hw, &s);
    memcpy(msg, s.state, LEN);
    memcpy(st, outer, LEN);
    hw->block(st, msg, false);
    memcpy(msg, st, LEN);
    memcpy(out, st, LEN);

    /* Un = HMAC(password, Un-1); the key is all of them XORed */
    for (uint32_t i = 1; i < iterations; i++) {
        if (i % ITERATIONS_PER_RUN == 0) {
            if (hw->release) hw->release();
            if (hw->acquire) hw->acquire();
        }
        memcpy(st, inner, LEN);
        hw->block(st, msg, false);
        memcpy(msg, st, LEN);
        memcpy(st, outer, LEN);
        hw->block(st, msg, false);
        memcpy(msg, st, LEN);
        for (int k = 0; k < LEN; k++) out[k] ^= st[k];
    }

    if (hw->release) hw->release();
    wipe(key, sizeof(key));
    wipe(inner, sizeof(inner));
    wipe(outer, sizeof(outer));
    wipe(st, sizeof(st));
    wipe(msg, sizeof(msg));
    wipe(&s, sizeof(s));
}
