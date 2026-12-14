/*
 * pl_text: small string validators and converters shared by the settings,
 * the web server checks and the uplinks. Pure C, host-tested.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One DNS label usable as a device hostname: 1-63 chars of [a-z0-9-],
 * not starting or ending with '-'. Lowercase only. */
bool pl_text_hostname_ok(const char *s);

/* A DNS name: dot-separated labels of [A-Za-z0-9-] (each 1-63, no leading or
 * trailing '-'), total length 1..max_len, no trailing dot. */
bool pl_text_dns_name_ok(const char *s, size_t max_len);

/* Every byte is printable ASCII (0x20-0x7e). allow_space=false also rejects ' '. */
bool pl_text_printable(const char *s, bool allow_space);

/* Exactly 2*n hex digits (either case) decoded into out[n]. */
bool pl_text_hex_decode(const char *hex, uint8_t *out, size_t n);

/* Lowercase ASCII letters in place. */
void pl_text_lower(char *s);

/* Strict dotted-quad IPv4 ("a.b.c.d", each 0-255, no leading '+', no
 * extra characters). Result in host byte order. */
bool pl_text_ipv4_parse(const char *s, uint32_t *out);

/* Format a host-byte-order IPv4 address; buf needs 16 bytes. Returns buf. */
char *pl_text_ipv4_format(uint32_t ip, char buf[16]);

#ifdef __cplusplus
}
#endif
