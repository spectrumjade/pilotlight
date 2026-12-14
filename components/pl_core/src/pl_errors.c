#include "pl_errors.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void pl_errors_clear(pl_errors_t *e) {
    if (e) memset(e, 0, sizeof(*e));
}

void pl_errors_add(pl_errors_t *e, const char *path, const char *fmt, ...) {
    if (!e) return;
    if (e->count >= PL_ERRORS_MAX) {
        e->truncated = true;
        return;
    }
    pl_error_t *it = &e->items[e->count++];
    snprintf(it->path, sizeof(it->path), "%s", path ? path : "");
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(it->msg, sizeof(it->msg), fmt, ap);
    va_end(ap);
}
