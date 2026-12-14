#include "pl_ratelimit.h"
#include <string.h>

static void make_key(const pl_ipaddr_t *src, uint8_t key[9]) {
    pl_ipaddr_t a = pl_ipaddr_normalize(src);
    memset(key, 0, 9);
    key[0] = a.family;
    memcpy(key + 1, a.a, a.family == 4 ? 4 : 8);
}

/* elapsed time, robust to the clock wrapping */
static bool before(uint32_t a, uint32_t b) { return (int32_t)(a - b) < 0; }

static pl_rl_slot_t *find(pl_ratelimit_t *rl, const uint8_t key[9], uint32_t now_s) {
    for (int i = 0; i < PL_RL_SLOTS; i++) {
        pl_rl_slot_t *s = &rl->slot[i];
        if (!s->used || memcmp(s->key, key, 9) != 0) continue;
        if (!before(now_s, s->locked_until_s) && now_s - s->last_s >= PL_RL_FORGET_S) {
            memset(s, 0, sizeof(*s));      /* forgotten */
            return NULL;
        }
        return s;
    }
    return NULL;
}

/* A free slot, else the least recently used unlocked one, else the LRU. */
static pl_rl_slot_t *take(pl_ratelimit_t *rl, const uint8_t key[9], uint32_t now_s) {
    pl_rl_slot_t *victim = NULL, *victim_locked = NULL;
    for (int i = 0; i < PL_RL_SLOTS; i++) {
        pl_rl_slot_t *s = &rl->slot[i];
        if (!s->used) {
            victim = s;
            break;
        }
        bool locked = before(now_s, s->locked_until_s);
        pl_rl_slot_t **v = locked ? &victim_locked : &victim;
        if (!*v || before(s->last_s, (*v)->last_s)) *v = s;
    }
    if (!victim) victim = victim_locked;
    memset(victim, 0, sizeof(*victim));
    memcpy(victim->key, key, 9);
    victim->used = true;
    victim->last_s = now_s;
    return victim;
}

void pl_rl_init(pl_ratelimit_t *rl) { memset(rl, 0, sizeof(*rl)); }

uint32_t pl_rl_check(pl_ratelimit_t *rl, const pl_ipaddr_t *src, uint32_t now_s) {
    uint32_t wait = 0;
    if (before(now_s, rl->global_locked_until_s)) wait = rl->global_locked_until_s - now_s;
    uint8_t key[9];
    make_key(src, key);
    pl_rl_slot_t *s = find(rl, key, now_s);
    if (s && before(now_s, s->locked_until_s)) {
        uint32_t w = s->locked_until_s - now_s;
        if (w > wait) wait = w;
    }
    return wait;
}

uint32_t pl_rl_failure(pl_ratelimit_t *rl, const pl_ipaddr_t *src, uint32_t now_s) {
    /* global window */
    if (rl->global_count == 0 || now_s - rl->global_window_start_s >= PL_RL_GLOBAL_WINDOW_S) {
        rl->global_window_start_s = now_s;
        rl->global_count = 0;
    }
    if (++rl->global_count >= PL_RL_GLOBAL) {
        rl->global_locked_until_s = now_s + PL_RL_GLOBAL_LOCK_S;
        rl->global_count = 0;
    }

    uint8_t key[9];
    make_key(src, key);
    pl_rl_slot_t *s = find(rl, key, now_s);
    if (!s) s = take(rl, key, now_s);
    if (s->failures < UINT16_MAX) s->failures++;
    s->last_s = now_s;
    uint32_t lock = 0;
    if (s->failures > PL_RL_FREE) {
        unsigned n = s->failures - PL_RL_FREE;
        lock = n >= 9 ? PL_RL_MAX_LOCK_S : (1u << n);
        if (lock > PL_RL_MAX_LOCK_S) lock = PL_RL_MAX_LOCK_S;
        s->locked_until_s = now_s + lock;
    }
    uint32_t g = before(now_s, rl->global_locked_until_s) ? rl->global_locked_until_s - now_s : 0;
    return g > lock ? g : lock;
}

void pl_rl_success(pl_ratelimit_t *rl, const pl_ipaddr_t *src) {
    uint8_t key[9];
    make_key(src, key);
    for (int i = 0; i < PL_RL_SLOTS; i++) {
        if (rl->slot[i].used && memcmp(rl->slot[i].key, key, 9) == 0) memset(&rl->slot[i], 0, sizeof(rl->slot[i]));
    }
}
