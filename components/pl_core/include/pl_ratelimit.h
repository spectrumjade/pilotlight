/*
 * Login rate limiter (docs/DESIGN.md 6.2). Per source (an IPv4 address, or
 * the /64 of an IPv6 address): PL_RL_FREE failures, then each further one
 * locks that source for 2^n s (n = failures beyond the free ones), capped at
 * PL_RL_MAX_LOCK_S. A source's count is forgotten PL_RL_FORGET_S after its
 * last failure, and on a successful login. Across all sources, PL_RL_GLOBAL
 * failures within PL_RL_GLOBAL_WINDOW_S lock every login for
 * PL_RL_GLOBAL_LOCK_S. Fixed-size LRU table; times are seconds from any
 * monotonic clock. The caller serialises access.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "pl_ipaddr.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PL_RL_SLOTS            16
#define PL_RL_FREE             5
#define PL_RL_MAX_LOCK_S       300
#define PL_RL_FORGET_S         900
#define PL_RL_GLOBAL           30
#define PL_RL_GLOBAL_WINDOW_S  60
#define PL_RL_GLOBAL_LOCK_S    60

typedef struct {
    uint8_t key[9];            /* family, then 4 (IPv4) or 8 (IPv6 /64) bytes */
    bool used;
    uint16_t failures;
    uint32_t last_s;           /* last failure (or check, for LRU) */
    uint32_t locked_until_s;
} pl_rl_slot_t;

typedef struct {
    pl_rl_slot_t slot[PL_RL_SLOTS];
    uint32_t global_window_start_s;
    uint16_t global_count;
    uint32_t global_locked_until_s;
} pl_ratelimit_t;

void pl_rl_init(pl_ratelimit_t *rl);

/* 0 if src may try a login now, else the seconds to wait. */
uint32_t pl_rl_check(pl_ratelimit_t *rl, const pl_ipaddr_t *src, uint32_t now_s);

/* Record a failed login; returns the lockout it caused (0 = none). */
uint32_t pl_rl_failure(pl_ratelimit_t *rl, const pl_ipaddr_t *src, uint32_t now_s);

/* A successful login clears src's record. */
void pl_rl_success(pl_ratelimit_t *rl, const pl_ipaddr_t *src);

#ifdef __cplusplus
}
#endif
