#include "pl_routes.h"
#include "ml_routes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool has_sep(const char *s) {
    for (; *s; s++) {
        if (*s == ',' || *s == ' ' || *s == ';' || *s == '\n' || *s == '\r' || *s == '\t') return true;
    }
    return false;
}

bool pl_route_check(const char *s, pl_route_family_t *family,
                    char *canon, size_t canon_size, char *err, size_t err_size) {
    char addr[PL_ROUTE_STR_MAX];
    if (!s || !s[0]) {
        snprintf(err, err_size, "empty prefix");
        return false;
    }
    if (strlen(s) >= PL_ROUTE_STR_MAX || has_sep(s)) {
        snprintf(err, err_size, "not a single prefix");
        return false;
    }
    const char *slash = strchr(s, '/');
    if (!slash) {
        snprintf(err, err_size, "needs a prefix length, e.g. 192.168.1.0/24");
        return false;
    }
    if (strcmp(slash, "/0") == 0) {
        snprintf(err, err_size, "default routes are not subnet routes: turn on exit_node instead");
        return false;
    }
    size_t alen = (size_t)(slash - s);
    memcpy(addr, s, alen);
    addr[alen] = '\0';

    if (strchr(s, ':')) {
        ml_route6_t r, host;
        if (ml_routes_parse6(s, &r, 1) != 1 || ml_routes_parse6(addr, &host, 1) != 1) {
            snprintf(err, err_size, "not a valid IPv6 prefix");
            return false;
        }
        ml_routes6_format(&r, canon, canon_size);
        if (memcmp(r.net, host.net, 16) != 0) {
            snprintf(err, err_size, "host bits are set; did you mean %s?", canon);
            return false;
        }
        *family = PL_ROUTE_V6;
    } else {
        ml_route_t r, host;
        if (ml_routes_parse(s, &r, 1) != 1 || ml_routes_parse(addr, &host, 1) != 1) {
            snprintf(err, err_size, "not a valid IPv4 prefix");
            return false;
        }
        ml_routes_format(&r, canon, canon_size);
        if (r.net != host.net) {
            snprintf(err, err_size, "host bits are set; did you mean %s?", canon);
            return false;
        }
        *family = PL_ROUTE_V4;
    }
    return true;
}

void pl_routes_check_list(const char routes[][PL_ROUTE_STR_MAX], int count, bool exit_node,
                          const char *path, pl_errors_t *errs) {
    int n4 = exit_node ? 1 : 0, n6 = 0;
    char p[PL_ERROR_PATH_MAX];
    if (count < 0 || count > PL_ROUTES_MAX) {
        pl_errors_add(errs, path, "at most %d prefixes", PL_ROUTES_MAX);
        return;
    }
    /* On the heap: this runs on small embedded task stacks. */
    char (*canon)[PL_ROUTE_STR_MAX] = calloc(PL_ROUTES_MAX, PL_ROUTE_STR_MAX);
    if (!canon) {
        pl_errors_add(errs, path, "out of memory");
        return;
    }
    for (int i = 0; i < count; i++) {
        snprintf(p, sizeof(p), "%s[%d]", path, i);
        pl_route_family_t fam;
        char e[PL_ERROR_MSG_MAX];
        canon[i][0] = '\0';
        if (!pl_route_check(routes[i], &fam, canon[i], sizeof(canon[i]), e, sizeof(e))) {
            pl_errors_add(errs, p, "%s", e);
            continue;
        }
        if (fam == PL_ROUTE_V4) n4++; else n6++;
        for (int j = 0; j < i; j++) {
            if (canon[j][0] && strcmp(canon[j], canon[i]) == 0) {
                pl_errors_add(errs, p, "duplicate of %s", canon[j]);
                break;
            }
        }
    }
    if (n4 > PL_ROUTES_MAX_V4) {
        pl_errors_add(errs, path, "at most %d IPv4 prefixes%s", PL_ROUTES_MAX_V4,
                      exit_node ? " (the exit node counts as one)" : "");
    }
    if (n6 > PL_ROUTES_MAX_V6) {
        pl_errors_add(errs, path, "at most %d IPv6 prefixes", PL_ROUTES_MAX_V6);
    }
    free(canon);
}

int pl_routes_build(const char routes[][PL_ROUTE_STR_MAX], int count, bool exit_node,
                    char *out, size_t out_size) {
    if (!out || out_size == 0) return -1;
    size_t o = 0;
    out[0] = '\0';
    for (int i = 0; i <= count; i++) {
        const char *r = i < count ? routes[i] : (exit_node ? "0.0.0.0/0" : NULL);
        if (!r) break;
        int w = snprintf(out + o, out_size - o, "%s%s", o ? "," : "", r);
        if (w < 0 || (size_t)w >= out_size - o) return -1;
        o += (size_t)w;
    }
    /* What MicroLink will do with it (both parsers must accept it). */
    ml_route_t r4[ML_MAX_ROUTES];
    ml_route6_t r6[ML_MAX_ROUTES];
    if (ml_routes_parse(out, r4, ML_MAX_ROUTES) < 0 || ml_routes_parse6(out, r6, ML_MAX_ROUTES) < 0) {
        return -1;
    }
    return (int)o;
}
