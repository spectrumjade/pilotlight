#include "pl_webcheck.h"
#include <string.h>
#include <strings.h>

/* ":port" with 1-5 digits, value 1..65535. s points at the ':'. */
static bool port_ok(const char *s, size_t n) {
    if (n < 2 || n > 6 || s[0] != ':') return false;
    unsigned v = 0;
    for (size_t i = 1; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') return false;
        v = v * 10 + (unsigned)(s[i] - '0');
    }
    return v >= 1 && v <= 65535;
}

static bool name_eq(const char *a, size_t an, const char *b) {
    size_t bn = strlen(b);
    if (an && a[an - 1] == '.') an--;
    if (bn && b[bn - 1] == '.') bn--;
    return an > 0 && an == bn && strncasecmp(a, b, an) == 0;
}

bool pl_host_check(const char *host, const pl_ipaddr_t *local, const char *const *names, size_t name_count) {
    if (!host || !local) return false;
    size_t n = strnlen(host, PL_HOST_HEADER_MAX + 1);
    if (n == 0 || n > PL_HOST_HEADER_MAX) return false;

    if (host[0] == '[') {
        const char *close = memchr(host, ']', n);
        if (!close) return false;
        size_t inner = (size_t)(close - host) - 1;
        size_t rest = n - inner - 2;
        if (rest && !port_ok(close + 1, rest)) return false;
        if (memchr(host + 1, '%', inner)) return false;          /* zone IDs */
        pl_ipaddr_t ip;
        if (!pl_ipaddr_parse_n(host + 1, inner, &ip) || ip.family != 6) return false;
        return pl_ipaddr_equal(&ip, local);
    }

    /* host[:port]: an unbracketed IPv6 literal has several ':' and fails here */
    size_t hn = n;
    const char *colon = memchr(host, ':', n);
    if (colon) {
        hn = (size_t)(colon - host);
        if (!port_ok(colon, n - hn)) return false;
    }
    if (hn == 0) return false;

    /* All digits and dots: an IPv4 literal or nothing (no names like "1.2.3") */
    bool numeric = true;
    for (size_t i = 0; i < hn; i++) {
        if (!((host[i] >= '0' && host[i] <= '9') || host[i] == '.')) {
            numeric = false;
            break;
        }
    }
    if (numeric) {
        pl_ipaddr_t ip;
        size_t ln = hn;
        if (host[ln - 1] == '.') return false;
        if (!pl_ipaddr_parse_n(host, ln, &ip)) return false;
        return pl_ipaddr_equal(&ip, local);
    }
    for (size_t i = 0; i < name_count; i++) {
        if (names[i] && name_eq(host, hn, names[i])) return true;
    }
    return false;
}

/* "application/json" or "application/json; charset=utf-8" etc. */
static bool media_type_is(const char *ct, const char *want) {
    if (!ct) return false;
    while (*ct == ' ' || *ct == '\t') ct++;
    size_t wn = strlen(want);
    if (strncasecmp(ct, want, wn) != 0) return false;
    const char *p = ct + wn;
    while (*p == ' ' || *p == '\t') p++;
    return *p == '\0' || *p == ';';
}

const char *pl_csrf_check(const char *method, const char *x_pl, const char *content_type,
                          size_t content_len, pl_body_kind_t expect) {
    if (!method) return "no method";
    if (strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0) return NULL;
    if (!x_pl || strcmp(x_pl, "1") != 0) return "missing X-PilotLight header";
    if (expect == PL_BODY_NONE) {
        return content_len > 0 ? "this endpoint takes no body" : NULL;
    }
    if (content_len == 0 && expect == PL_BODY_BINARY) return "empty body";
    if (content_len == 0) return NULL;   /* JSON endpoints treat no body as {} */
    const char *want = expect == PL_BODY_JSON ? "application/json" : "application/octet-stream";
    if (!media_type_is(content_type, want)) {
        return expect == PL_BODY_JSON ? "Content-Type must be application/json"
                                      : "Content-Type must be application/octet-stream";
    }
    return NULL;
}
