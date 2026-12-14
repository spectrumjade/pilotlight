#include "pl_backoff.h"

void pl_backoff_init(pl_backoff_t *b, uint32_t base_ms, uint32_t max_ms, uint8_t jitter_pct) {
    if (base_ms == 0) base_ms = 1;
    if (max_ms < base_ms) max_ms = base_ms;
    if (jitter_pct > 100) jitter_pct = 100;
    b->base_ms = base_ms;
    b->max_ms = max_ms;
    b->jitter_pct = jitter_pct;
    b->attempt = 0;
}

void pl_backoff_reset(pl_backoff_t *b) {
    b->attempt = 0;
}

uint32_t pl_backoff_next(pl_backoff_t *b, uint32_t rand32) {
    /* base * 2^attempt, saturating at max without overflowing */
    uint64_t d = b->base_ms;
    for (uint32_t i = 0; i < b->attempt && d < b->max_ms; i++) d <<= 1;
    if (d > b->max_ms) d = b->max_ms;
    if (b->attempt < UINT32_MAX) b->attempt++;

    if (b->jitter_pct > 0) {
        uint64_t j = d * b->jitter_pct / 100;         /* max deviation */
        uint64_t span = 2 * j + 1;                    /* [-j, +j] */
        int64_t off = (int64_t)(rand32 % span) - (int64_t)j;
        int64_t v = (int64_t)d + off;
        d = v < 1 ? 1 : (uint64_t)v;
    }
    return (uint32_t)d;
}
