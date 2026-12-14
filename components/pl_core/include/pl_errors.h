/*
 * pl_errors: a bounded list of {path, message} validation errors, so an API
 * client can show every problem next to the field it belongs to.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_ERRORS_MAX     16
#define PL_ERROR_PATH_MAX 48
#define PL_ERROR_MSG_MAX  112

typedef struct {
    char path[PL_ERROR_PATH_MAX];   /* e.g. "wifi.networks[1].password", "" for the document */
    char msg[PL_ERROR_MSG_MAX];
} pl_error_t;

typedef struct {
    uint8_t count;
    bool truncated;                 /* more errors than PL_ERRORS_MAX occurred */
    pl_error_t items[PL_ERRORS_MAX];
} pl_errors_t;

void pl_errors_clear(pl_errors_t *e);

/* Append an error; path and message are truncated to fit. NULL e is allowed
 * (the error is dropped). */
void pl_errors_add(pl_errors_t *e, const char *path, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

static inline bool pl_errors_any(const pl_errors_t *e) { return e && e->count > 0; }

#ifdef __cplusplus
}
#endif
