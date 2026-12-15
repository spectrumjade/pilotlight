/*
 * pl_ts: owns the MicroLink instance (docs/DESIGN.md 3.3).
 *
 * One task does all lifecycle work (init/start, rebind on network changes,
 * stop/destroy/init/start when Tailscale settings change), driven by uplink
 * and settings events, and polls MicroLink's state at 1 Hz: MicroLink's own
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
    bool has_ip6;                      /* the control plane assigned a tailnet IPv6 address */
    bool ip6_in_use;                   /* ... and it is configured (exit node / IPv6 routes) */
    uint8_t vpn_ip6[16];
    uint16_t derp_region;              /* home DERP region in use, 0 before the netmap */
    bool derp_connected;
    const char *portmap_method;        /* "PCP", "NAT-PMP" or "UPnP"; NULL: the router forwards no port */
    uint32_t portmap_ip;               /* the public address it forwards, host byte order */
    uint16_t portmap_port;
    int peer_count;
    uint32_t connected_for_s;          /* 0 if not CONNECTED */
    uint32_t no_uplink_s;              /* how long the uplink has been down (0: up) */
    uint32_t no_tailscale_s;           /* how long the uplink has been up without CONNECTED */
    uint32_t init_failures;
    char auth_url[MICROLINK_AUTH_URL_MAX];   /* set in NEEDS_LOGIN */
    char advertised_routes[128];       /* what was passed to microlink_init (may be cut short) */
    char dns_name[128];                /* own MagicDNS name, e.g. "x.tail1234.ts.net"; "" if unknown */
} pl_ts_status_t;

/* Start the manager task. MicroLink itself starts on the first uplink UP
 * (and never without WiFi settings). */
esp_err_t pl_ts_start(void);

void pl_ts_get_status(pl_ts_status_t *out);

/* Restart MicroLink with the current settings (asynchronous). Settings
 * changes restart it by themselves (PL_SETTINGS_EVT_CHANGED). */
void pl_ts_restart(void);

/* Copy up to max peers; returns the number copied. */
int pl_ts_get_peers(microlink_peer_info_t *out, int max);

/* The DERP regions of the current DERP map (empty before the first netmap,
 * or when MicroLink isn't running). Returns how many were copied. */
int pl_ts_get_derp_regions(microlink_derp_region_info_t *out, int max);

/* The device's own MagicDNS name (as in pl_ts_status_t.dns_name). Returns
 * false, with buf empty, if it isn't known (yet). */
bool pl_ts_get_dns_name(char *buf, size_t len);

/* DNS for clients using the device as exit node (pl_exitdns): advertised to
 * the tailnet as the PeerAPI port. */
#define PL_TS_EXIT_DNS_PORT 8053

/* The tailnet IPv4 address (host byte order) while MicroLink runs as an exit
 * node, else 0. */
uint32_t pl_ts_exit_node_ip(void);

/* Does the tailnet policy let this peer (IPv4, host byte order) use it? */
bool pl_ts_exit_dns_allowed(uint32_t peer_ip);

const char *pl_ts_state_name(microlink_state_t st);

#ifdef __cplusplus
}
#endif
