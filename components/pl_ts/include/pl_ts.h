/*
 * pl_ts: owns the MicroLink instance (docs/DESIGN.md 2).
 *
 * One task does all lifecycle work (init/start/rebind, later reinit), driven
 * by uplink events, and polls MicroLink's state at 1 Hz: MicroLink's own
 * state callback only reports some transitions and runs on MicroLink's
 * tasks, where microlink_stop() is refused.
 *
 * MicroLink keeps pointers to config strings (auth key, device name) for
 * the life of the instance, so pl_ts owns those buffers.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "microlink.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool running;                      /* a MicroLink instance exists */
    microlink_state_t state;
    uint32_t vpn_ip;                   /* host byte order, 0 if none */
    int peer_count;
    uint32_t connected_for_s;          /* 0 if not CONNECTED */
    uint32_t init_failures;
    char auth_url[MICROLINK_AUTH_URL_MAX];   /* set in NEEDS_LOGIN */
    char advertised_routes[128];       /* what was passed to microlink_init (may be cut short) */
} pl_ts_status_t;

/* Start the manager task. MicroLink itself starts on the first uplink UP
 * (and never without WiFi settings). */
esp_err_t pl_ts_start(void);

void pl_ts_get_status(pl_ts_status_t *out);

/* Copy up to max peers; returns the number copied. */
int pl_ts_get_peers(microlink_peer_info_t *out, int max);

const char *pl_ts_state_name(microlink_state_t st);

#ifdef __cplusplus
}
#endif
