#include "pl_password.h"
#include <string.h>

void pl_password_generate(char *out, size_t len, pl_random_fn_t rnd) {
    static const char alphabet[] = PL_PASSWORD_ALPHABET;
    const unsigned n = sizeof(alphabet) - 1;
    const unsigned limit = 256 - (256 % n);      /* reject bytes >= limit */
    size_t i = 0;
    while (i < len) {
        uint8_t b[16];
        rnd(b, sizeof(b));
        for (size_t k = 0; k < sizeof(b) && i < len; k++) {
            if (b[k] < limit) out[i++] = alphabet[b[k] % n];
        }
        memset(b, 0, sizeof(b));
    }
    out[len] = '\0';
}

int pl_const_time_streq(const char *a, const char *b) {
    size_t na = strlen(a), nb = strlen(b);
    unsigned char d = (unsigned char)(na != nb);
    for (size_t i = 0; i < na && i < nb; i++) d |= (unsigned char)(a[i] ^ b[i]);
    return d == 0;
}
