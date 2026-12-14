/*
 * IP address values for pure code: parsing literals, IPv4-mapped
 * normalisation, comparison. Network byte order throughout.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t family;     /* 4 or 6; 0 = none */
    uint8_t a[16];      /* IPv4 in a[0..3] */
} pl_ipaddr_t;

/* Parse an IPv4 dotted quad or an IPv6 literal (RFC 4291 text forms,
 * including "::" and a trailing dotted quad; no zone ID, no brackets). */
bool pl_ipaddr_parse(const char *s, pl_ipaddr_t *out);

/* Parse n bytes of s (not NUL-terminated). */
bool pl_ipaddr_parse_n(const char *s, size_t n, pl_ipaddr_t *out);

pl_ipaddr_t pl_ipaddr_v4(uint32_t host_order);
pl_ipaddr_t pl_ipaddr_v6(const uint8_t a[16]);

/* ::ffff:a.b.c.d becomes the IPv4 address; anything else is unchanged. */
pl_ipaddr_t pl_ipaddr_normalize(const pl_ipaddr_t *ip);

/* Equal after normalising both. */
bool pl_ipaddr_equal(const pl_ipaddr_t *x, const pl_ipaddr_t *y);

bool pl_ipaddr_is_loopback(const pl_ipaddr_t *ip);

#ifdef __cplusplus
}
#endif
