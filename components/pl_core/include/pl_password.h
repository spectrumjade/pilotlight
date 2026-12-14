/*
 * Generated passwords (admin password, rescue AP key): characters from an
 * alphabet without lookalikes (no 0/O, 1/l/I, 2/Z, 5/S, 8/B), drawn from
 * random bytes without modulo bias.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_PASSWORD_ALPHABET "abcdefghjkmnpqrstuvwxyzACDEFGHJKLMNPQRTUVWXY34679"

/* Source of random bytes (esp_fill_random on the device). */
typedef void (*pl_random_fn_t)(void *buf, size_t len);

/* Fill out with len characters and a NUL (out holds len + 1 bytes). */
void pl_password_generate(char *out, size_t len, pl_random_fn_t rnd);

/* Equal strings, in time that depends only on the lengths. */
int pl_const_time_streq(const char *a, const char *b);

#ifdef __cplusplus
}
#endif
