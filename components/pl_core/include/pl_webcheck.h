/*
 * Request checks for the web server (docs/DESIGN.md 6.2): the Host header
 * rule (DNS-rebinding defense) and the CSRF rule. Pure functions.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "pl_ipaddr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PL_HOST_HEADER_MAX 255

/* True if a Host header value is acceptable for a request that arrived on
 * local address *local: an IP literal equal to it (IPv4, or [IPv6] with
 * IPv4-mapped forms equal to their IPv4 address; no zone ID), or one of
 * names[] (case-insensitive, one trailing dot ignored on either side).
 * An optional ":port" (1-65535) is allowed after either form. */
bool pl_host_check(const char *host, const pl_ipaddr_t *local, const char *const *names, size_t name_count);

typedef enum {
    PL_BODY_NONE = 0,     /* the endpoint takes no body (any sent is refused) */
    PL_BODY_JSON,         /* application/json */
    PL_BODY_BINARY,       /* application/octet-stream (OTA upload) */
} pl_body_kind_t;

/* The CSRF rule. Safe methods (GET, HEAD) always pass. Any other method
 * needs "X-PilotLight: 1"; a body (content_len > 0, or the endpoint expects
 * one) needs the endpoint's content type (parameters such as charset are
 * allowed). x_pl and content_type are NULL when the header is absent.
 * Returns NULL if the request passes, else a short reason. */
const char *pl_csrf_check(const char *method, const char *x_pl, const char *content_type,
                          size_t content_len, pl_body_kind_t expect);

#ifdef __cplusplus
}
#endif
