/*
 * DNS for exit-node clients (docs/DESIGN.md 4.6). Tailscale clients send all
 * their DNS to the exit node they use, as HTTP POSTs to its PeerAPI address
 * (PL_TS_EXIT_DNS_PORT on the tailnet IPv4 address). This forwards the
 * queries to the DNS servers the device got from its own network.
 *
 * Listens on the tailnet address only, and only while the device is
 * connected as an exit node.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t answered;
    uint32_t failed;         /* no DNS server answered in time */
    uint32_t refused;        /* clients the tailnet policy gives no internet access */
} pl_exitdns_stats_t;

esp_err_t pl_exitdns_start(void);
void pl_exitdns_get_stats(pl_exitdns_stats_t *out);

#ifdef __cplusplus
}
#endif
