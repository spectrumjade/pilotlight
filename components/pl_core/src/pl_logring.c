#include "pl_logring.h"
#include <string.h>

#define TIME_BYTES 5
#define HEADER     (1 + TIME_BYTES)

/* Record: u8 len, uptime in ms (TIME_BYTES, little-endian: 34 years), then
 * len bytes of text (no NUL). seq is implicit: records
 * are consecutive from first_seq. */

void pl_logring_init(pl_logring_t *r, void *mem, size_t size) {
    memset(r, 0, sizeof(*r));
    r->buf = mem;
    r->size = size;
    r->first_seq = r->next_seq = 1;
}

static uint8_t byte_at(const pl_logring_t *r, size_t off) { return r->buf[(r->head + off) % r->size]; }

static void drop_oldest(pl_logring_t *r) {
    size_t rec = HEADER + byte_at(r, 0);
    r->head = (r->head + rec) % r->size;
    r->used -= rec;
    r->first_seq++;
}

void pl_logring_push(pl_logring_t *r, uint64_t up_ms, const char *line, size_t len) {
    if (!r->buf || r->size < PL_LOGRING_LINE_MAX + HEADER) return;
    char clean[PL_LOGRING_LINE_MAX];
    size_t n = 0;
    for (size_t i = 0; i < len && n < sizeof(clean); i++) {
        char c = line[i];
        if (c == 0x1b && i + 1 < len && line[i + 1] == '[') {      /* ESC [ ... final byte */
            i += 2;
            while (i < len && !(line[i] >= 0x40 && line[i] <= 0x7e)) i++;
            continue;
        }
        if (c == '\r' || c == '\n') continue;
        clean[n++] = c;
    }
    if (n == 0) return;
    while (r->size - r->used < HEADER + n) drop_oldest(r);
    size_t w = (r->head + r->used) % r->size;
    r->buf[w] = (uint8_t)n;
    for (size_t i = 0; i < TIME_BYTES; i++) r->buf[(w + 1 + i) % r->size] = (uint8_t)(up_ms >> (8 * i));
    for (size_t i = 0; i < n; i++) r->buf[(w + HEADER + i) % r->size] = (uint8_t)clean[i];
    r->used += HEADER + n;
    r->next_seq++;
}

int pl_logring_read(const pl_logring_t *r, uint32_t after, pl_logring_cb_t cb, void *ctx) {
    char text[PL_LOGRING_LINE_MAX + 1];
    size_t off = 0;
    uint32_t seq = r->first_seq;
    int visited = 0;
    while (off < r->used) {
        size_t n = byte_at(r, off);
        if ((int32_t)(seq - after) > 0) {
            uint64_t up_ms = 0;
            for (size_t i = 0; i < TIME_BYTES; i++) up_ms |= (uint64_t)byte_at(r, off + 1 + i) << (8 * i);
            for (size_t i = 0; i < n; i++) text[i] = (char)byte_at(r, off + HEADER + i);
            text[n] = '\0';
            visited++;
            if (!cb(ctx, seq, up_ms, text)) break;
        }
        off += HEADER + n;
        seq++;
    }
    return visited;
}

bool pl_log_line_has_tag(const char *line, size_t len, const char *tag) {
    const char *p = line, *end = line + len;
    while (p + 1 < end && p[0] == '\x1b' && p[1] == '[') {    /* colour */
        p += 2;
        while (p < end && *p != 'm') p++;
        if (p < end) p++;
    }
    while (p + 1 < end && !(p[0] == ')' && p[1] == ' ')) {    /* "W (1234) " */
        if (*p == '\n') return false;
        p++;
    }
    if (p + 1 >= end) return false;
    p += 2;
    size_t tl = strlen(tag);
    return (size_t)(end - p) > tl && memcmp(p, tag, tl) == 0 && p[tl] == ':';
}
