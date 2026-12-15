/*
 * DNS over HTTP as Tailscale clients speak it to an exit node (docs/DESIGN.md
 * 4.6): an HTTP/1.1 POST of a raw DNS query to /dns-query (RFC 8484). Pure:
 * request parsing and DNS message checks; pl_exitdns does the networking.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_DOH_PATH        "/dns-query"
#define PL_DOH_HEAD_MAX    2048     /* request line and headers */
#define PL_DOH_QUERY_MAX   1232     /* DNS query */
#define PL_DNS_HEADER_LEN  12

typedef enum {
    PL_DOH_MORE = 0,     /* incomplete: read on */
    PL_DOH_READY,        /* a whole request: query at buf + head_len */
    PL_DOH_ERROR,        /* answer `status` and close the connection */
} pl_doh_result_t;

typedef struct {
    int status;          /* PL_DOH_ERROR: HTTP status */
    size_t head_len;     /* up to and including the blank line */
    size_t body_len;
    bool keep_alive;
} pl_doh_req_t;

/* Parse the request at the start of buf (len bytes, need not end in NUL). */
pl_doh_result_t pl_doh_parse(const char *buf, size_t len, pl_doh_req_t *out);

/* Response head for a status. body_len is for 200 (a DNS message); other
 * statuses have no body. Returns its length, 0 if it doesn't fit. */
size_t pl_doh_response_head(int status, size_t body_len, bool keep_alive, char *out, size_t cap);

/* A standard DNS query with exactly one question. */
bool pl_dns_query_ok(const uint8_t *q, size_t len);

/* r answers q: a response with q's ID and question (an error response may
 * leave the question out). */
bool pl_dns_reply_matches(const uint8_t *q, size_t qlen, const uint8_t *r, size_t rlen);

static inline uint16_t pl_dns_id(const uint8_t *m) { return (uint16_t)(m[0] << 8 | m[1]); }
static inline void pl_dns_set_id(uint8_t *m, uint16_t id) { m[0] = (uint8_t)(id >> 8); m[1] = (uint8_t)id; }

#ifdef __cplusplus
}
#endif
