/*
 * IPv4 forwarding guard (docs/DESIGN.md 4.4).
 *
 * MicroLink turns IP forwarding on so the tailnet can reach the LAN (subnet
 * routes) and the internet (exit node). lwIP would then also forward the
 * other way: a LAN host (or a rescue-AP client) that points a route at this
 * device could push packets into the tunnel. The guard drops, on the
 * interfaces registered here (the LAN-side ones we own), every IPv4 packet
 * that is not addressed to that interface itself: its own address, a
 * broadcast or a multicast group. Replies to forwarded (NAT'ed) traffic are
 * addressed to the device, so they pass; the WireGuard interface is not
 * registered and is not checked.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "esp_netif.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Guard this interface (up to 4). Call before it carries traffic. */
esp_err_t pl_fwd_guard_watch(esp_netif_t *netif);

/* Packets dropped since boot. */
uint32_t pl_fwd_guard_drops(void);

#ifdef __cplusplus
}
#endif
