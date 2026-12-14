#include "pl_ipaddr.h"
#include <string.h>

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Strict dotted quad: four decimal octets 0..255, no leading zeros. */
static bool parse_v4(const char *s, size_t n, uint8_t out[4]) {
    size_t i = 0;
    for (int part = 0; part < 4; part++) {
        if (part > 0) {
            if (i >= n || s[i] != '.') return false;
            i++;
        }
        size_t start = i;
        unsigned v = 0;
        while (i < n && s[i] >= '0' && s[i] <= '9' && i - start < 3) {
            v = v * 10 + (unsigned)(s[i] - '0');
            i++;
        }
        size_t len = i - start;
        if (len == 0 || v > 255 || (len > 1 && s[start] == '0')) return false;
        out[part] = (uint8_t)v;
    }
    return i == n;
}

static bool parse_v6(const char *s, size_t n, uint8_t out[16]) {
    uint16_t words[8];
    int count = 0, gap = -1;
    size_t i = 0;
    if (n >= 2 && s[0] == ':' && s[1] == ':') {
        gap = 0;
        i = 2;
        if (i == n) goto done;
    } else if (n >= 1 && s[0] == ':') {
        return false;
    }
    while (i < n) {
        if (count >= 8) return false;
        /* a trailing dotted quad fills the last two words */
        size_t j = i;
        while (j < n && s[j] != ':' && s[j] != '.') j++;
        if (j < n && s[j] == '.') {
            uint8_t v4[4];
            if (count > 6 || !parse_v4(s + i, n - i, v4)) return false;
            words[count++] = (uint16_t)(v4[0] << 8 | v4[1]);
            words[count++] = (uint16_t)(v4[2] << 8 | v4[3]);
            i = n;
            break;
        }
        size_t len = j - i;
        if (len == 0 || len > 4) return false;
        unsigned w = 0;
        for (size_t k = i; k < j; k++) {
            int h = hexval(s[k]);
            if (h < 0) return false;
            w = w << 4 | (unsigned)h;
        }
        words[count++] = (uint16_t)w;
        i = j;
        if (i == n) break;
        i++;                               /* the ':' */
        if (i < n && s[i] == ':') {        /* "::" */
            if (gap >= 0) return false;
            gap = count;
            i++;
            if (i == n) break;
        } else if (i == n) {
            return false;                  /* trailing single ':' */
        }
    }
done:
    if (gap < 0 && count != 8) return false;
    if (gap >= 0 && count > 7) return false;
    memset(out, 0, 16);
    int k = 0;
    for (int w = 0; w < count; w++) {
        if (w == gap) k += 8 - count;
        out[2 * k] = (uint8_t)(words[w] >> 8);
        out[2 * k + 1] = (uint8_t)words[w];
        k++;
    }
    return true;
}

bool pl_ipaddr_parse_n(const char *s, size_t n, pl_ipaddr_t *out) {
    pl_ipaddr_t ip = { 0 };
    if (!s || n == 0 || n > 45) return false;
    if (memchr(s, ':', n)) {
        if (!parse_v6(s, n, ip.a)) return false;
        ip.family = 6;
    } else {
        if (!parse_v4(s, n, ip.a)) return false;
        ip.family = 4;
    }
    if (out) *out = ip;
    return true;
}

bool pl_ipaddr_parse(const char *s, pl_ipaddr_t *out) {
    return s && pl_ipaddr_parse_n(s, strlen(s), out);
}

pl_ipaddr_t pl_ipaddr_v4(uint32_t h) {
    pl_ipaddr_t ip = { .family = 4 };
    ip.a[0] = (uint8_t)(h >> 24);
    ip.a[1] = (uint8_t)(h >> 16);
    ip.a[2] = (uint8_t)(h >> 8);
    ip.a[3] = (uint8_t)h;
    return ip;
}

pl_ipaddr_t pl_ipaddr_v6(const uint8_t a[16]) {
    pl_ipaddr_t ip = { .family = 6 };
    memcpy(ip.a, a, 16);
    return ip;
}

pl_ipaddr_t pl_ipaddr_normalize(const pl_ipaddr_t *ip) {
    static const uint8_t mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
    pl_ipaddr_t r = *ip;
    if (ip->family == 6 && memcmp(ip->a, mapped, 12) == 0) {
        memset(&r, 0, sizeof(r));
        r.family = 4;
        memcpy(r.a, ip->a + 12, 4);
    }
    return r;
}

bool pl_ipaddr_equal(const pl_ipaddr_t *x, const pl_ipaddr_t *y) {
    pl_ipaddr_t a = pl_ipaddr_normalize(x), b = pl_ipaddr_normalize(y);
    if (a.family == 0 || a.family != b.family) return false;
    return memcmp(a.a, b.a, a.family == 4 ? 4 : 16) == 0;
}

bool pl_ipaddr_is_loopback(const pl_ipaddr_t *ip) {
    static const uint8_t v6lo[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
    pl_ipaddr_t a = pl_ipaddr_normalize(ip);
    if (a.family == 4) return a.a[0] == 127;
    return a.family == 6 && memcmp(a.a, v6lo, 16) == 0;
}
