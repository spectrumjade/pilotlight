/*
 * pl_routes: the subnet routes / exit node settings, checked with MicroLink's
 * own parsers (ml_routes_parse / ml_routes_parse6) so that whatever Pilot
 * Light accepts is exactly what microlink_init() will accept, plus stricter
 * rules (docs/DESIGN.md 4.1):
 *   - an explicit prefix length is required ("192.168.1.0/24", not an address);
 *   - host bits must be zero (MicroLink would silently clear them);
 *   - default routes (/0) are rejected: use exit_node;
 *   - no duplicates; at most 8 IPv4 (the exit node counts as one) and 8 IPv6.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "pl_errors.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PL_ROUTE_STR_MAX     50    /* longest prefix text + NUL ("ffff:...:ffff/128" is 43) */
#define PL_ROUTES_MAX_V4     8     /* ML_MAX_ROUTES, exit node included */
#define PL_ROUTES_MAX_V6     8
#define PL_ROUTES_MAX        (PL_ROUTES_MAX_V4 + PL_ROUTES_MAX_V6)
/* Big enough for the longest list microlink_init() can take. */
#define PL_ROUTES_ML_STR_MAX (PL_ROUTES_MAX * PL_ROUTE_STR_MAX + 16)

typedef enum { PL_ROUTE_V4 = 4, PL_ROUTE_V6 = 6 } pl_route_family_t;

/* Check one prefix. On success fills *family and canon (the canonical text,
 * e.g. "fd12:3456::/64"). On failure writes a human-readable reason to err. */
bool pl_route_check(const char *s, pl_route_family_t *family,
                    char *canon, size_t canon_size, char *err, size_t err_size);

/* Check a whole route list; errors go to errs under "<path>[i]" / "<path>". */
void pl_routes_check_list(const char routes[][PL_ROUTE_STR_MAX], int count, bool exit_node,
                          const char *path, pl_errors_t *errs);

/* Build microlink_config_t.advertise_routes: the routes separated by ',', plus
 * "0.0.0.0/0" when exit_node. Returns the length, or -1 if out is too small or
 * MicroLink's parsers reject the result. "" (0) means "advertise nothing". */
int pl_routes_build(const char routes[][PL_ROUTE_STR_MAX], int count, bool exit_node,
                    char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
