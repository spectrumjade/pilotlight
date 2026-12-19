/*
 * Log ring: the most recent log lines in a fixed buffer, each with the
 * uptime it was logged at and a sequence number, so a client can poll for "lines after N"
 * (GET /api/logs?after=N). Oldest lines are dropped to make room. The
 * caller serialises access.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_LOGRING_LINE_MAX 255   /* longer lines are cut */

typedef struct {
    uint8_t *buf;
    size_t size;
    size_t head;        /* oldest record */
    size_t used;        /* bytes in use */
    uint32_t first_seq; /* seq of the oldest record */
    uint32_t next_seq;  /* seq the next line gets (starts at 1) */
} pl_logring_t;

void pl_logring_init(pl_logring_t *r, void *mem, size_t size);

/* Add one line. Trailing CR/LF and ANSI colour sequences are removed;
 * empty lines are skipped. */
void pl_logring_push(pl_logring_t *r, uint64_t up_ms, const char *line, size_t len);

/* Called for each line, oldest first; return false to stop. text is NUL-
 * terminated. */
typedef bool (*pl_logring_cb_t)(void *ctx, uint32_t seq, uint64_t up_ms, const char *text);

/* Visit the lines with seq > after. Returns the number visited. */
int pl_logring_read(const pl_logring_t *r, uint32_t after, pl_logring_cb_t cb, void *ctx);

/* Whether an ESP-IDF log line ("W (1234) tag: text", possibly in colour,
 * possibly cut short after the tag) comes from tag. */
bool pl_log_line_has_tag(const char *line, size_t len, const char *tag);

#ifdef __cplusplus
}
#endif
