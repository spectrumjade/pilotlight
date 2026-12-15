/* DNS over HTTP for exit-node clients (DESIGN 4.6): request parsing, DNS message checks. */
#include <stdlib.h>
#include <string.h>
#include "pl_doh.h"
#include "pl_test.h"

static const uint8_t Q[] = { 0x12, 0x34, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 7, 'E', 'x', 'a', 'm', 'p', 'l', 'e',
                             3, 'c', 'o', 'm', 0, 0, 1, 0, 1 };

/* Parse from an exactly sized heap copy, so ASan sees any over-read. */
static pl_doh_result_t parse(const void *p, size_t n, pl_doh_req_t *r) {
    char *b = malloc(n ? n : 1);
    memcpy(b, p, n);
    pl_doh_result_t res = pl_doh_parse(b, n, r);
    free(b);
    return res;
}

static int err(const char *req) {
    pl_doh_req_t r;
    return parse(req, strlen(req), &r) == PL_DOH_ERROR ? r.status : 0;
}

#define CT "Content-Type: application/dns-message\r\n"

static void test_request(void) {
    /* as Go's HTTP client sends it */
    char b[512];
    int n = snprintf(b, sizeof(b), "POST /dns-query HTTP/1.1\r\nHost: 100.64.0.1:8053\r\nUser-Agent: tailscaled/1.90\r\n"
                     "Content-Length: %u\r\nAccept: application/dns-message\r\n" CT "Accept-Encoding: gzip\r\n\r\n",
                     (unsigned)sizeof(Q));
    memcpy(b + n, Q, sizeof(Q));
    pl_doh_req_t r;
    for (size_t i = 0; i < (size_t)n + sizeof(Q); i++) PL_CHECK(parse(b, i, &r) == PL_DOH_MORE);
    PL_CHECK(parse(b, (size_t)n + sizeof(Q), &r) == PL_DOH_READY);
    PL_CHECK_EQ_U(r.head_len, n);
    PL_CHECK_EQ_U(r.body_len, sizeof(Q));
    PL_CHECK(r.keep_alive);
    PL_CHECK(parse(b, (size_t)n + sizeof(Q) + 5, &r) == PL_DOH_READY);       /* pipelined bytes left alone */
    PL_CHECK_EQ_U(r.body_len, sizeof(Q));

    const char *c = "POST /dns-query?x=1 HTTP/1.1\r\ncontent-length:12\r\n" CT "Connection: Close\r\n\r\n123456789012";
    PL_CHECK(parse(c, strlen(c), &r) == PL_DOH_READY);
    PL_CHECK(!r.keep_alive);

    PL_CHECK_EQ_U(err("GET /dns-query HTTP/1.1\r\n\r\n"), 405);
    PL_CHECK_EQ_U(err("GET / HTTP/1.1\r\n\r\n"), 404);
    PL_CHECK_EQ_U(err("POST /dns-queryx HTTP/1.1\r\n\r\n"), 404);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/2.0\r\n\r\n"), 400);
    PL_CHECK_EQ_U(err("garbage\r\n\r\n"), 400);
    PL_CHECK_EQ_U(err("\r\n\r\n"), 400);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/1.1\r\n" CT "\r\n"), 411);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/1.1\r\n" CT "Transfer-Encoding: chunked\r\n\r\n"), 411);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/1.1\r\nContent-Length: 12\r\n\r\n"), 415);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/1.1\r\nContent-Length: 12\r\nContent-Type: text/plain\r\n\r\n"), 415);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/1.1\r\nContent-Length: 11\r\n" CT "\r\n"), 400);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/1.1\r\nContent-Length: -1\r\n" CT "\r\n"), 400);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/1.1\r\nContent-Length: 12\r\nContent-Length: 13\r\n" CT "\r\n"), 400);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/1.1\r\nContent-Length: 99999999999999999999999\r\n" CT "\r\n"), 413);
    PL_CHECK_EQ_U(err("POST /dns-query HTTP/1.1\r\nno colon\r\n\r\n"), 400);

    char big[PL_DOH_HEAD_MAX];
    memset(big, 'a', sizeof(big));
    PL_CHECK(parse(big, sizeof(big) - 1, &r) == PL_DOH_MORE);
    PL_CHECK(parse(big, sizeof(big), &r) == PL_DOH_ERROR);
    PL_CHECK_EQ_U(r.status, 431);
}

static void test_response(void) {
    char h[160];
    size_t n = pl_doh_response_head(200, 45, true, h, sizeof(h));
    PL_CHECK_EQ_U(n, strlen(h));
    PL_CHECK_STR(h, "HTTP/1.1 200 OK\r\nContent-Type: application/dns-message\r\nContent-Length: 45\r\n\r\n");
    PL_CHECK(pl_doh_response_head(431, 0, false, h, sizeof(h)) > 0);
    PL_CHECK(pl_doh_response_head(504, 7, false, h, sizeof(h)) > 0);
    PL_CHECK_STR(h, "HTTP/1.1 504 Gateway Timeout\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
    PL_CHECK_EQ_U(pl_doh_response_head(200, 45, true, h, 20), 0);
}

static void test_dns(void) {
    uint8_t q[sizeof(Q)], r[sizeof(Q) + 16];
    memcpy(q, Q, sizeof(q));
    PL_CHECK(pl_dns_query_ok(q, sizeof(q)));
    for (size_t i = 0; i < sizeof(q); i++) PL_CHECK(!pl_dns_query_ok(q, i));
    q[2] |= 0x80; PL_CHECK(!pl_dns_query_ok(q, sizeof(q))); q[2] = 1;        /* a response */
    q[5] = 2; PL_CHECK(!pl_dns_query_ok(q, sizeof(q))); q[5] = 1;
    q[12] = 0xC0; PL_CHECK(!pl_dns_query_ok(q, sizeof(q))); q[12] = 7;

    memset(r, 0, sizeof(r));
    memcpy(r, q, sizeof(q));
    PL_CHECK(!pl_dns_reply_matches(q, sizeof(q), r, sizeof(r)));             /* not a response */
    r[2] |= 0x80;
    PL_CHECK(pl_dns_reply_matches(q, sizeof(q), r, sizeof(r)));
    r[13] = 'e'; PL_CHECK(pl_dns_reply_matches(q, sizeof(q), r, sizeof(r))); /* case doesn't matter */
    r[13] = 'f'; PL_CHECK(!pl_dns_reply_matches(q, sizeof(q), r, sizeof(r))); r[13] = 'E';
    r[26] = 28; PL_CHECK(!pl_dns_reply_matches(q, sizeof(q), r, sizeof(r))); r[26] = 1;   /* other type */
    r[0] ^= 1; PL_CHECK(!pl_dns_reply_matches(q, sizeof(q), r, sizeof(r))); r[0] ^= 1;
    PL_CHECK(!pl_dns_reply_matches(q, sizeof(q), r, 11));
    r[5] = 0; PL_CHECK(!pl_dns_reply_matches(q, sizeof(q), r, 12));
    r[3] = 1; PL_CHECK(pl_dns_reply_matches(q, sizeof(q), r, 12));           /* FORMERR, no question */
    pl_dns_set_id(q, 0xBEEF);
    PL_CHECK_EQ_U(pl_dns_id(q), 0xBEEF);
}

int main(void) {
    PL_TEST_RUN(test_request);
    PL_TEST_RUN(test_response);
    PL_TEST_RUN(test_dns);
    PL_TEST_DONE();
}
