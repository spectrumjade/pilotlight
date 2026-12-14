/*
 * Web sessions (docs/DESIGN.md 5.2): up to PL_SESSION_MAX opaque 128-bit
 * tokens in RAM, each ending after PL_SESSION_IDLE_S without use or
 * PL_SESSION_ABS_S after login. Tokens travel as 32 lowercase hex
 * characters. The caller supplies the random bytes and a monotonic clock
 * in seconds, and serialises access.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_SESSION_MAX       4
#define PL_SESSION_IDLE_S    1800
#define PL_SESSION_ABS_S     43200
#define PL_SESSION_TOKEN_LEN 16
#define PL_SESSION_HEX_LEN   (2 * PL_SESSION_TOKEN_LEN)

typedef struct {
    bool used;
    uint8_t token[PL_SESSION_TOKEN_LEN];
    uint32_t created_s, last_s;
} pl_session_t;

typedef struct {
    pl_session_t s[PL_SESSION_MAX];
} pl_sessions_t;

void pl_sessions_init(pl_sessions_t *t);

/* Start a session with the given random token; when the table is full the
 * least recently used session ends. hex_out gets the token as text. */
void pl_sessions_create(pl_sessions_t *t, const uint8_t token[PL_SESSION_TOKEN_LEN], uint32_t now_s,
                        char hex_out[PL_SESSION_HEX_LEN + 1]);

/* Index of the live session with this token (refreshing its idle timer),
 * or -1. Expired sessions found on the way are ended. */
int pl_sessions_check(pl_sessions_t *t, const char *hex, uint32_t now_s);

/* End the session with this token; true if there was one. */
bool pl_sessions_end(pl_sessions_t *t, const char *hex);

/* End every session except index keep (-1: all). */
void pl_sessions_end_all_except(pl_sessions_t *t, int keep);

/* Extract the token from an "Authorization: Bearer <token>" value; false if
 * the value has another form. out gets PL_SESSION_HEX_LEN + 1 bytes. */
bool pl_session_bearer(const char *authorization, char out[PL_SESSION_HEX_LEN + 1]);

#ifdef __cplusplus
}
#endif
