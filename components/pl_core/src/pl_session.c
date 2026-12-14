#include "pl_session.h"
#include <string.h>
#include <strings.h>

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool decode(const char *hex, uint8_t out[PL_SESSION_TOKEN_LEN]) {
    if (!hex || strnlen(hex, PL_SESSION_HEX_LEN + 1) != PL_SESSION_HEX_LEN) return false;
    for (int i = 0; i < PL_SESSION_TOKEN_LEN; i++) {
        int h = hexval(hex[2 * i]), l = hexval(hex[2 * i + 1]);
        if (h < 0 || l < 0) return false;
        out[i] = (uint8_t)(h << 4 | l);
    }
    return true;
}

/* constant time in the token contents */
static bool token_eq(const uint8_t *a, const uint8_t *b) {
    uint8_t d = 0;
    for (int i = 0; i < PL_SESSION_TOKEN_LEN; i++) d |= a[i] ^ b[i];
    return d == 0;
}

static bool expired(const pl_session_t *s, uint32_t now_s) {
    return now_s - s->last_s >= PL_SESSION_IDLE_S || now_s - s->created_s >= PL_SESSION_ABS_S;
}

void pl_sessions_init(pl_sessions_t *t) { memset(t, 0, sizeof(*t)); }

void pl_sessions_create(pl_sessions_t *t, const uint8_t token[PL_SESSION_TOKEN_LEN], uint32_t now_s,
                        char hex_out[PL_SESSION_HEX_LEN + 1]) {
    for (int i = 0; i < PL_SESSION_MAX; i++) {
        if (t->s[i].used && expired(&t->s[i], now_s)) memset(&t->s[i], 0, sizeof(t->s[i]));
    }
    pl_session_t *slot = NULL;     /* a free slot, else the least recently used */
    for (int i = 0; i < PL_SESSION_MAX && !(slot && !slot->used); i++) {
        pl_session_t *s = &t->s[i];
        if (!slot || !s->used || (int32_t)(s->last_s - slot->last_s) < 0) slot = s;
    }
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    memcpy(slot->token, token, PL_SESSION_TOKEN_LEN);
    slot->created_s = slot->last_s = now_s;
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < PL_SESSION_TOKEN_LEN; i++) {
        hex_out[2 * i] = hx[token[i] >> 4];
        hex_out[2 * i + 1] = hx[token[i] & 15];
    }
    hex_out[PL_SESSION_HEX_LEN] = '\0';
}

int pl_sessions_check(pl_sessions_t *t, const char *hex, uint32_t now_s) {
    uint8_t tok[PL_SESSION_TOKEN_LEN];
    if (!decode(hex, tok)) return -1;
    int found = -1;
    for (int i = 0; i < PL_SESSION_MAX; i++) {
        pl_session_t *s = &t->s[i];
        if (!s->used) continue;
        if (expired(s, now_s)) {
            memset(s, 0, sizeof(*s));
            continue;
        }
        if (token_eq(s->token, tok)) found = i;
    }
    if (found >= 0) t->s[found].last_s = now_s;
    return found;
}

bool pl_sessions_end(pl_sessions_t *t, const char *hex) {
    uint8_t tok[PL_SESSION_TOKEN_LEN];
    if (!decode(hex, tok)) return false;
    for (int i = 0; i < PL_SESSION_MAX; i++) {
        if (t->s[i].used && token_eq(t->s[i].token, tok)) {
            memset(&t->s[i], 0, sizeof(t->s[i]));
            return true;
        }
    }
    return false;
}

void pl_sessions_end_all_except(pl_sessions_t *t, int keep) {
    for (int i = 0; i < PL_SESSION_MAX; i++) {
        if (i != keep) memset(&t->s[i], 0, sizeof(t->s[i]));
    }
}

bool pl_session_bearer(const char *v, char out[PL_SESSION_HEX_LEN + 1]) {
    if (!v) return false;
    while (*v == ' ') v++;
    if (strncasecmp(v, "Bearer ", 7) != 0) return false;
    v += 7;
    while (*v == ' ') v++;
    size_t n = strlen(v);
    while (n && v[n - 1] == ' ') n--;
    if (n != PL_SESSION_HEX_LEN) return false;
    memcpy(out, v, n);
    out[n] = '\0';
    return true;
}
