#include "pl_improv.h"
#include <string.h>

static const char HDR[] = "IMPROV";
#define HDR_LEN 6

void pl_improv_init(pl_improv_parser_t *p) {
    p->n = 0;
}

pl_improv_result_t pl_improv_feed(pl_improv_parser_t *p, uint8_t byte, pl_improv_frame_t *frame,
                                  uint8_t *spill, size_t *spill_len) {
    if (p->n < HDR_LEN) {
        if (byte == (uint8_t)HDR[p->n]) {
            p->buf[p->n++] = byte;
            return PL_IMPROV_HOLD;
        }
        /* not a header after all: give back what was held, and this byte
         * unless it starts a new header */
        memcpy(spill, p->buf, p->n);
        *spill_len = p->n;
        if (byte == (uint8_t)HDR[0]) {
            p->buf[0] = byte;
            p->n = 1;
            return PL_IMPROV_PASS;     /* n was > 0, or byte would have matched above */
        }
        spill[(*spill_len)++] = byte;
        p->n = 0;
        return PL_IMPROV_PASS;
    }
    p->buf[p->n++] = byte;
    if (p->n < HDR_LEN + 3) return PL_IMPROV_HOLD;           /* version, type, length */
    size_t len = p->buf[HDR_LEN + 2];
    size_t total = HDR_LEN + 3 + len + 1;
    if (p->n < total) return PL_IMPROV_HOLD;
    uint8_t sum = 0;
    for (size_t i = 0; i < total - 1; i++) sum = (uint8_t)(sum + p->buf[i]);
    bool ok = p->buf[HDR_LEN] == 1 && sum == p->buf[total - 1];
    if (ok) {
        frame->type = p->buf[HDR_LEN + 1];
        frame->len = (uint8_t)len;
        memcpy(frame->data, p->buf + HDR_LEN + 3, len);
    }
    memset(p->buf, 0, sizeof(p->buf));       /* may have held a WiFi password */
    p->n = 0;
    return ok ? PL_IMPROV_FRAME : PL_IMPROV_BAD;
}

uint8_t pl_improv_parse_rpc(const pl_improv_frame_t *f, pl_improv_rpc_t *out) {
    memset(out, 0, sizeof(*out));
    if (f->type != PL_IMPROV_TYPE_RPC || f->len < 2) return PL_IMPROV_ERR_INVALID_RPC;
    out->cmd = f->data[0];
    size_t dlen = f->data[1];
    if (2 + dlen != f->len) return PL_IMPROV_ERR_INVALID_RPC;
    const uint8_t *d = f->data + 2;
    switch (out->cmd) {
    case PL_IMPROV_CMD_WIFI: {
        if (dlen < 1) return PL_IMPROV_ERR_INVALID_RPC;
        size_t sl = d[0];
        if (sl < 1 || sl > 32 || 1 + sl + 1 > dlen) return PL_IMPROV_ERR_INVALID_RPC;
        size_t pl = d[1 + sl];
        if (pl > 64 || 1 + sl + 1 + pl != dlen) return PL_IMPROV_ERR_INVALID_RPC;
        memcpy(out->ssid, d + 1, sl);
        memcpy(out->password, d + 2 + sl, pl);
        if (memchr(out->ssid, 0, sl) || memchr(out->password, 0, pl)) return PL_IMPROV_ERR_INVALID_RPC;
        return PL_IMPROV_ERR_NONE;
    }
    case PL_IMPROV_CMD_GET_STATE:
    case PL_IMPROV_CMD_GET_INFO:
    case PL_IMPROV_CMD_GET_NETWORKS:
    case PL_IMPROV_CMD_NETWORK_STATE:
        return PL_IMPROV_ERR_NONE;
    default:
        return PL_IMPROV_ERR_UNKNOWN_RPC;
    }
}

size_t pl_improv_build(uint8_t type, const uint8_t *data, size_t len, uint8_t *out) {
    if (len > 255) return 0;
    memcpy(out, HDR, HDR_LEN);
    out[HDR_LEN] = 1;
    out[HDR_LEN + 1] = type;
    out[HDR_LEN + 2] = (uint8_t)len;
    if (len) memcpy(out + HDR_LEN + 3, data, len);
    size_t n = HDR_LEN + 3 + len;
    uint8_t sum = 0;
    for (size_t i = 0; i < n; i++) sum = (uint8_t)(sum + out[i]);
    out[n] = sum;
    return n + 1;
}

size_t pl_improv_build_state(uint8_t state, uint8_t *out) {
    return pl_improv_build(PL_IMPROV_TYPE_STATE, &state, 1, out);
}

size_t pl_improv_build_error(uint8_t err, uint8_t *out) {
    return pl_improv_build(PL_IMPROV_TYPE_ERROR, &err, 1, out);
}

size_t pl_improv_build_result(uint8_t cmd, const char *const *strs, size_t n, uint8_t *out) {
    uint8_t data[255];
    size_t len = 2;
    for (size_t i = 0; i < n; i++) {
        size_t sl = strlen(strs[i]);
        if (sl > 255 || len + 1 + sl > sizeof(data)) return 0;
        data[len++] = (uint8_t)sl;
        memcpy(data + len, strs[i], sl);
        len += sl;
    }
    data[0] = cmd;
    data[1] = (uint8_t)(len - 2);
    return pl_improv_build(PL_IMPROV_TYPE_RESULT, data, len, out);
}
