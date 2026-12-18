/* PBKDF2-HMAC-SHA256 with a C block function in place of the SHA peripheral. */
#include <string.h>
#include "pl_pbkdf2.h"
#include "pl_test.h"

static bool s_locked;
static unsigned s_acquired, s_run, s_longest_run, s_blocks;

static void acquire(void) {
    PL_CHECK(!s_locked);
    s_locked = true;
    s_acquired++;
    s_run = 0;
}

static void release(void) {
    PL_CHECK(s_locked);
    s_locked = false;
}

static uint32_t ror(uint32_t x, int n) { return x >> n | x << (32 - n); }

static uint32_t be32(const uint8_t *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void block(uint8_t *state, const uint8_t *data, bool first) {
    static const uint32_t iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
    uint32_t h[8], v[8], w[64];
    PL_CHECK(s_locked);
    PL_CHECK((uintptr_t)state % 4 == 0 && (uintptr_t)data % 4 == 0);   /* the peripheral reads words */
    s_blocks++;
    if (++s_run > s_longest_run) s_longest_run = s_run;
    for (int i = 0; i < 8; i++) v[i] = h[i] = first ? iv[i] : be32(state + 4 * i);
    for (int i = 0; i < 64; i++) {
        if (i < 16) w[i] = be32(data + 4 * i);
        else w[i] = w[i - 16] + w[i - 7] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ w[i - 15] >> 3) +
                    (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ w[i - 2] >> 10);
        uint32_t t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) +
                      k[i] + w[i];
        uint32_t t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) +
                      ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof(v[0]));
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) {
        h[i] += v[i];
        for (int b = 0; b < 4; b++) state[4 * i + b] = (uint8_t)(h[i] >> (24 - 8 * b));
    }
}

static const pl_sha256_hw_t HW = { acquire, release, block };

static void check(const void *pw, size_t pw_len, const void *salt, size_t salt_len, uint32_t iterations,
                  const char *want) {
    uint8_t out[32];
    char hex[65];
    s_acquired = s_longest_run = s_blocks = 0;
    pl_pbkdf2_sha256(&HW, pw, pw_len, salt, salt_len, iterations, out);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", out[i]);
    PL_CHECK_STR(hex, want);
    PL_CHECK(!s_locked);
}

int main(void) {
    uint8_t salt[180], count[16];
    char pw[200];
    for (int i = 0; i < 16; i++) count[i] = (uint8_t)i;

    /* RFC 7914, section 11 (first 32 bytes) */
    check("passwd", 6, "salt", 4, 1, "55ac046e56e3089fec1691c22544b605f94185216dde0465e68b9d57c20dacbc");
    check("Password", 8, "NaCl", 4, 80000, "4ddcd8f60b98be21830cee5ef22701f9641a4418d04c0414aeff08876b34ab56");

    /* The rest: Python's hashlib.pbkdf2_hmac. As the device stores passwords: */
    check("correct horse battery", 21, count, 16, 10000,
          "5fe0c82de56e5fd98d1c202f10378395aaae0985130fbadd92465776c0b297f4");
    PL_CHECK_EQ_U(s_blocks, 4 + 2 * 9999);      /* two per iteration */
    PL_CHECK_EQ_U(s_acquired, 100);             /* given up in between ... */
    PL_CHECK(s_longest_run <= 202);             /* ... so never held for long */

    /* Passwords around the block size (longer ones are hashed first) */
    check("", 0, count, 16, 3, "f826e75fcd86ff4fd3471c1737c7cfe3313fd8c73d9487f14f5225e9897dfb83");
    memset(pw, 'a', sizeof(pw));
    check(pw, 64, count, 16, 100, "4fa58ae293e2cdd58fef74555517847487837f2193795ee82448eeb71c31d13c");
    memset(pw, 'b', sizeof(pw));
    check(pw, 65, count, 16, 101, "d0bace12d30e8cb6a3468ad31683882327e63f72c87b2e01815cbca672b0e145");

    /* Salts around the size where the padding needs another block */
    memset(pw, 'c', sizeof(pw));
    memset(salt, 's', sizeof(salt));
    check(pw, 200, salt, 51, 250, "c2b50d78b5af2a80fcc103c47a4df3ebfd1bbbe100fd3133cf37c85fc7899d16");
    check("pw", 2, salt, 52, 2, "e5c64aee0a904c3026d4d4df71eead4fc65052543f8542286b4cc82c461d99b5");
    check("pw", 2, salt, 180, 2, "b0f63e06f66523252d0e9073edb01276b2469daa609975bdbd24e02e0ccbf770");
    PL_TEST_DONE();
}
