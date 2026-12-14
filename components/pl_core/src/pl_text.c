#include "pl_text.h"
#include <stdio.h>
#include <string.h>

static bool is_alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
}

static bool label_ok(const char *s, size_t len, bool lower_only) {
    if (len == 0 || len > 63) return false;
    if (s[0] == '-' || s[len - 1] == '-') return false;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (lower_only && c >= 'A' && c <= 'Z') return false;
        if (!is_alnum(c) && c != '-') return false;
    }
    return true;
}

bool pl_text_hostname_ok(const char *s) {
    return s && label_ok(s, strlen(s), true);
}

bool pl_text_dns_name_ok(const char *s, size_t max_len) {
    if (!s) return false;
    size_t len = strlen(s);
    if (len == 0 || len > max_len) return false;
    const char *p = s;
    while (1) {
        const char *dot = strchr(p, '.');
        size_t l = dot ? (size_t)(dot - p) : strlen(p);
        if (!label_ok(p, l, false)) return false;   /* also rejects "", "a..b", "a." */
        if (!dot) return true;
        p = dot + 1;
    }
}

bool pl_text_printable(const char *s, bool allow_space) {
    if (!s) return false;
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c > 0x7e) return false;
        if (!allow_space && c == ' ') return false;
    }
    return true;
}

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool pl_text_hex_decode(const char *hex, uint8_t *out, size_t n) {
    if (!hex || strlen(hex) != 2 * n) return false;
    for (size_t i = 0; i < n; i++) {
        int hi = hexval(hex[2 * i]), lo = hexval(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        if (out) out[i] = (uint8_t)(hi << 4 | lo);
    }
    return true;
}

void pl_text_lower(char *s) {
    for (; s && *s; s++) {
        if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a');
    }
}

bool pl_text_ipv4_parse(const char *s, uint32_t *out) {
    if (!s) return false;
    uint32_t addr = 0;
    for (int part = 0; part < 4; part++) {
        if (part > 0) {
            if (*s != '.') return false;
            s++;
        }
        int digits = 0;
        uint32_t v = 0;
        while (*s >= '0' && *s <= '9' && digits < 3) {
            v = v * 10 + (uint32_t)(*s - '0');
            s++;
            digits++;
        }
        if (digits == 0 || v > 255) return false;
        addr = addr << 8 | v;
    }
    if (*s) return false;
    if (out) *out = addr;
    return true;
}

char *pl_text_ipv4_format(uint32_t ip, char buf[16]) {
    snprintf(buf, 16, "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)((ip >> 16) & 0xff),
             (unsigned)((ip >> 8) & 0xff), (unsigned)(ip & 0xff));
    return buf;
}
