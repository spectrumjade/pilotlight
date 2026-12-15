#include "pl_doh.h"
#include <stdio.h>
#include <string.h>

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

/* [s, s+n) equals the lower-case string want, ignoring case */
static bool ieq(const char *s, size_t n, const char *want) {
    if (strlen(want) != n) return false;
    for (size_t i = 0; i < n; i++) {
        if (lower(s[i]) != want[i]) return false;
    }
    return true;
}

static pl_doh_result_t fail(pl_doh_req_t *out, int status) {
    out->status = status;
    out->keep_alive = false;
    return PL_DOH_ERROR;
}

pl_doh_result_t pl_doh_parse(const char *buf, size_t len, pl_doh_req_t *out) {
    memset(out, 0, sizeof(*out));
    size_t head = 0;
    for (size_t i = 3; i < len && i < PL_DOH_HEAD_MAX && !head; i++) {
        if (memcmp(buf + i - 3, "\r\n\r\n", 4) == 0) head = i + 1;
    }
    if (!head) return len >= PL_DOH_HEAD_MAX ? fail(out, 431) : PL_DOH_MORE;
    out->head_len = head;

    /* request line: METHOD SP target SP HTTP/1.x */
    const char *end = buf + head - 2;                   /* after the last header's CRLF */
    const char *eol = memchr(buf, '\r', head);
    const char *sp1 = memchr(buf, ' ', (size_t)(eol - buf));
    const char *sp2 = sp1 ? memchr(sp1 + 1, ' ', (size_t)(eol - sp1 - 1)) : NULL;
    if (!sp2 || eol - sp2 != 9 || memcmp(sp2 + 1, "HTTP/1.", 7) != 0) return fail(out, 400);
    bool keep = sp2[8] == '1';
    size_t plen = (size_t)(sp2 - sp1 - 1), want = sizeof(PL_DOH_PATH) - 1;
    if (plen < want || memcmp(sp1 + 1, PL_DOH_PATH, want) != 0 || (plen > want && sp1[1 + want] != '?')) {
        return fail(out, 404);
    }
    if (sp1 - buf != 4 || memcmp(buf, "POST", 4) != 0) return fail(out, 405);

    bool have_len = false, have_type = false;
    size_t body = 0;
    for (const char *p = eol + 2; p < end;) {
        const char *e = memchr(p, '\r', (size_t)(end - p));
        if (!e || e[1] != '\n') return fail(out, 400);
        const char *colon = memchr(p, ':', (size_t)(e - p));
        if (!colon || colon == p) return fail(out, 400);
        size_t nlen = (size_t)(colon - p);
        const char *v = colon + 1, *ve = e;
        while (v < ve && (*v == ' ' || *v == '\t')) v++;
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
        size_t vlen = (size_t)(ve - v);
        if (ieq(p, nlen, "content-length")) {
            if (have_len || vlen == 0) return fail(out, 400);
            for (size_t i = 0; i < vlen; i++) {
                if (v[i] < '0' || v[i] > '9') return fail(out, 400);
                body = body * 10 + (size_t)(v[i] - '0');
                if (body > PL_DOH_QUERY_MAX) return fail(out, 413);
            }
            have_len = true;
        } else if (ieq(p, nlen, "content-type")) {
            have_type = ieq(v, vlen, "application/dns-message");
        } else if (ieq(p, nlen, "transfer-encoding")) {
            return fail(out, 411);
        } else if (ieq(p, nlen, "connection")) {
            if (ieq(v, vlen, "close")) keep = false;
            else if (ieq(v, vlen, "keep-alive")) keep = true;
        }
        p = e + 2;
    }
    if (!have_len) return fail(out, 411);
    if (!have_type) return fail(out, 415);
    if (body < PL_DNS_HEADER_LEN) return fail(out, 400);
    out->body_len = body;
    out->keep_alive = keep;
    return len - head >= body ? PL_DOH_READY : PL_DOH_MORE;
}

static const char *reason(int status) {
    switch (status) {
    case 200: return "OK";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 411: return "Length Required";
    case 413: return "Content Too Large";
    case 415: return "Unsupported Media Type";
    case 431: return "Request Header Fields Too Large";
    case 504: return "Gateway Timeout";
    default:  return "Bad Request";
    }
}

size_t pl_doh_response_head(int status, size_t body_len, bool keep_alive, char *out, size_t cap) {
    int n = snprintf(out, cap, "HTTP/1.1 %d %s\r\n%sContent-Length: %u\r\n%s\r\n", status, reason(status),
                     status == 200 ? "Content-Type: application/dns-message\r\n" : "",
                     status == 200 ? (unsigned)body_len : 0u, keep_alive ? "" : "Connection: close\r\n");
    return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

/* Offset after the single question, 0 if malformed */
static size_t question_end(const uint8_t *m, size_t len) {
    size_t i = PL_DNS_HEADER_LEN;
    while (i < len && m[i]) {
        if (m[i] & 0xC0) return 0;                      /* nothing to point back to yet */
        i += (size_t)m[i] + 1;
    }
    return i + 5 <= len && i - PL_DNS_HEADER_LEN < 255 ? i + 5 : 0;
}

bool pl_dns_query_ok(const uint8_t *q, size_t len) {
    return len >= PL_DNS_HEADER_LEN && len <= PL_DOH_QUERY_MAX && !(q[2] & 0xF8) && q[4] == 0 && q[5] == 1 &&
           question_end(q, len) != 0;
}

bool pl_dns_reply_matches(const uint8_t *q, size_t qlen, const uint8_t *r, size_t rlen) {
    if (!pl_dns_query_ok(q, qlen) || rlen < PL_DNS_HEADER_LEN) return false;
    if (pl_dns_id(q) != pl_dns_id(r) || !(r[2] & 0x80)) return false;
    if (r[4] == 0 && r[5] == 0) return (r[3] & 0x0F) != 0;
    size_t qe = question_end(q, qlen);
    if (r[4] != 0 || r[5] != 1 || question_end(r, rlen) != qe) return false;
    for (size_t i = PL_DNS_HEADER_LEN; i < qe; i++) {
        if (lower((char)q[i]) != lower((char)r[i])) return false;
    }
    return true;
}
