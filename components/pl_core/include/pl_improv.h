/*
 * Improv Serial v1 (https://www.improv-wifi.com/serial/), pure: a byte-at-a-
 * time parser that tells frames apart from console input, and frame
 * builders. Frame: "IMPROV", version 1, type, length, data, checksum (sum
 * of every byte before it, mod 256).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    PL_IMPROV_TYPE_STATE = 0x01,
    PL_IMPROV_TYPE_ERROR = 0x02,
    PL_IMPROV_TYPE_RPC = 0x03,
    PL_IMPROV_TYPE_RESULT = 0x04,
};
enum {
    PL_IMPROV_STATE_READY = 0x02,         /* "authorized": no extra step needed */
    PL_IMPROV_STATE_PROVISIONING = 0x03,
    PL_IMPROV_STATE_PROVISIONED = 0x04,
};
enum {
    PL_IMPROV_ERR_NONE = 0x00,
    PL_IMPROV_ERR_INVALID_RPC = 0x01,
    PL_IMPROV_ERR_UNKNOWN_RPC = 0x02,
    PL_IMPROV_ERR_UNABLE_TO_CONNECT = 0x03,
    PL_IMPROV_ERR_UNKNOWN = 0xFF,
};
enum {
    PL_IMPROV_CMD_WIFI = 0x01,
    PL_IMPROV_CMD_GET_STATE = 0x02,
    PL_IMPROV_CMD_GET_INFO = 0x03,
    PL_IMPROV_CMD_GET_NETWORKS = 0x04,
    PL_IMPROV_CMD_NETWORK_STATE = 0x07,   /* result: PL_IMPROV_NET_* flags in decimal, then URLs */
};

#define PL_IMPROV_NET_ONLINE  0x01
#define PL_IMPROV_NET_WIFI    0x02      /* can use WiFi */

#define PL_IMPROV_FRAME_MAX (6 + 3 + 255 + 1)

typedef struct {
    uint8_t type;
    uint8_t len;
    uint8_t data[255];
} pl_improv_frame_t;

typedef struct {
    uint8_t buf[PL_IMPROV_FRAME_MAX];
    size_t n;
} pl_improv_parser_t;

typedef enum {
    PL_IMPROV_PASS = 0,      /* not ours: the spill bytes go to the console */
    PL_IMPROV_HOLD,          /* maybe a frame: wait for more */
    PL_IMPROV_FRAME,         /* a valid frame is in *frame */
    PL_IMPROV_BAD,           /* looked like a frame but the version or checksum is wrong: dropped */
} pl_improv_result_t;

void pl_improv_init(pl_improv_parser_t *p);

/* spill must hold 7 bytes; *spill_len is set on PL_IMPROV_PASS. */
pl_improv_result_t pl_improv_feed(pl_improv_parser_t *p, uint8_t byte, pl_improv_frame_t *frame,
                                  uint8_t *spill, size_t *spill_len);

typedef struct {
    uint8_t cmd;
    char ssid[33];
    char password[65];
} pl_improv_rpc_t;

/* An RPC frame's command; PL_IMPROV_ERR_NONE or the error to report. */
uint8_t pl_improv_parse_rpc(const pl_improv_frame_t *f, pl_improv_rpc_t *out);

/* Builders: write a whole frame to out (PL_IMPROV_FRAME_MAX bytes), return its length. */
size_t pl_improv_build(uint8_t type, const uint8_t *data, size_t len, uint8_t *out);
size_t pl_improv_build_state(uint8_t state, uint8_t *out);
size_t pl_improv_build_error(uint8_t err, uint8_t *out);
/* An RPC result: n strings (each <= 255 bytes; all together must fit). 0 if too long. */
size_t pl_improv_build_result(uint8_t cmd, const char *const *strs, size_t n, uint8_t *out);

#ifdef __cplusplus
}
#endif
