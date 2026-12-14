/*
 * pl_backoff: exponential backoff with symmetric jitter.
 *
 * Pure C (host-tested). The caller supplies the random number, so the
 * sequence is deterministic in tests.
 */
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t base_ms;      /* first delay */
    uint32_t max_ms;       /* cap (before jitter) */
    uint8_t  jitter_pct;   /* 0-100: delay varies by +/- this percentage */
    uint32_t attempt;      /* number of delays handed out since reset */
} pl_backoff_t;

/* base_ms > 0 and max_ms >= base_ms expected; out-of-range values are fixed
 * up (base 0 -> 1, max < base -> base, jitter > 100 -> 100). */
void pl_backoff_init(pl_backoff_t *b, uint32_t base_ms, uint32_t max_ms, uint8_t jitter_pct);

/* Forget the history: the next delay is base_ms again. */
void pl_backoff_reset(pl_backoff_t *b);

/* The delay before the next attempt: min(max, base * 2^attempt), then moved
 * by up to +/- jitter_pct using rand32 (any uniformly random 32-bit value).
 * Never 0, never more than max_ms * (100 + jitter_pct) / 100. */
uint32_t pl_backoff_next(pl_backoff_t *b, uint32_t rand32);

#ifdef __cplusplus
}
#endif
